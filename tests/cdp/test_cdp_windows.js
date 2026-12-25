// A second page over the protocol: a window of its own, with its own session,
// frames, console, input, picture and end, beside the app's page.

const { launch, connect, page, fixture } = require('./cdp_client.js');

const served = launch(fixture);
const app = page(served);
const b = connect(served.browser);

b.call('Target.setDiscoverTargets', { discover: true });
b.call('Target.setAutoAttach', { autoAttach: true, waitForDebuggerOnStart: true, flatten: true });
const first = b.event('Target.attachedToTarget').params.sessionId;

// ── a blank one ────────────────────────────────────────────────────────────
const { targetId } = b.call('Target.createTarget', { url: 'about:blank', width: 500, height: 400 });
const mine = (p) => p.targetInfo.targetId === targetId;
assert(b.events.some((e) => e.method === 'Target.targetCreated' && mine(e.params)), 'created, before the answer');
const s = b.event('Target.attachedToTarget', mine).params.sessionId;
assert(s !== first, 'with a session of its own');
assert(b.call('Target.getTargets').targetInfos.length === 2, 'two pages');
for (const domain of ['Page', 'Runtime', 'DOM', 'Network']) b.call(domain + '.enable', {}, s);
b.call('Page.setLifecycleEventsEnabled', { enabled: true }, s);
const frame = b.call('Page.getFrameTree', {}, s).frameTree.frame;
assert(frame.id === targetId && frame.url === 'about:blank', 'its frame: ' + JSON.stringify(frame));
assert(b.value('location.href', s) === 'about:blank', 'evaluated there');

// ── navigated ──────────────────────────────────────────────────────────────
const own = (method, pred = () => true) => {
    const e = b.events;
    let found;
    assert(waitUntil(() => (found = e.find((m) => m.sessionId === s && m.method === method && pred(m.params))), { wallMs: 5, timeoutMs: 60000 }),
           'the event ' + method);
    return found.params;
};
{
    b.events.length = 0;
    const { loaderId, errorText } = b.call('Page.navigate', { url: 'bro://app/index.html' }, s);
    assert(loaderId && !errorText, 'it goes: ' + errorText);
    const to = own('Page.frameNavigated').frame;
    assert(to.id === targetId && to.loaderId === loaderId, 'the same frame, the loader we were told');
    own('Page.lifecycleEvent', (p) => p.name === 'load' && p.loaderId === loaderId);
    own('Runtime.consoleAPICalled', (p) => p.args[0].value === 'page is up');
    assert(b.value('document.title', s) === 'DevTools fixture', 'the page is there');
    assert(b.value('innerWidth + "x" + innerHeight', s) === '500x400', 'as big as we said');
    assert(!b.events.some((e) => e.sessionId === first && e.method === 'Page.frameNavigated'), 'the app\'s page went nowhere');
}

// ── input goes to it alone ─────────────────────────────────────────────────
{
    const before = app.value('document.getElementById("count").textContent');
    const at = b.value('(() => { const r = document.getElementById("add").getBoundingClientRect(); return { x: r.x + r.width / 2, y: r.y + r.height / 2 }; })()', s);
    for (const type of ['mousePressed', 'mouseReleased'])
        b.call('Input.dispatchMouseEvent', { type, x: at.x, y: at.y, button: 'left', clickCount: 1 }, s);
    assert(b.value('document.getElementById("count").textContent', s) === '1', 'clicked');
    assert(app.value('document.getElementById("count").textContent') === before, 'and not the app\'s page');
    b.value('document.getElementById("name").focus(), 0', s);
    b.call('Input.insertText', { text: 'typed' }, s);
    assert(b.value('document.getElementById("name").value', s) === 'typed', 'typed');
}

// ── its picture ────────────────────────────────────────────────────────────
{
    const { data } = b.call('Page.captureScreenshot', { format: 'png' }, s);
    const head = atob(data.slice(0, 32));
    const side = (i) => (head.charCodeAt(i + 2) << 8) | head.charCodeAt(i + 3);
    assert(side(16) === 500 && side(20) === 400, 'the window\'s size: ' + side(16) + 'x' + side(20));
}

// ── one the app opened, and the end of both ────────────────────────────────
{
    b.events.length = 0;
    app.value('window.other = window.open("index.html"), 0');
    const other = b.event('Target.attachedToTarget').params.targetInfo.targetId;
    assert(b.call('Target.getTargets').targetInfos.length === 3, 'a page as well');
    for (const id of [other, targetId]) {
        b.call('Target.closeTarget', { targetId: id });
        b.event('Target.targetDestroyed', (p) => p.targetId === id);
    }
    b.event('Target.detachedFromTarget', (p) => p.sessionId === s);
    assert(b.call('Target.getTargets').targetInfos.length === 1, 'the app\'s page is left');
    assert(app.value('1 + 1') === 2, 'and answers');
    assert(b.ask('Target.createTarget', { url: 'https://example.com/' }).error, 'a page that is not the app\'s is refused');
}

b.ws.close();
app.ws.close();
served.stop();
console.log('PASS test_cdp_windows');
