// Network and Fetch over the protocol: what the page asks for and gets, the
// bodies, and answering, changing and failing its requests.

const { launch, page, until, fixture } = require('./cdp_client.js');

const served = launch(fixture, 'net');   // its WebSocket reaches a server of ours
const c = page(served);

// Nothing listens on port 9 of this machine: only an answer of ours arrives.
const api = 'http://127.0.0.1:9/api';
const ask = (url, init = '{}') => c.start('Runtime.evaluate', {
    awaitPromise: true, returnByValue: true,
    expression: `fetch(${JSON.stringify(url)}, ${init}).then(async (r) => ({ status: r.status, text: await r.text(), type: r.headers.get('content-type') }), (e) => ({ error: e.name }))` });
const got = (id) => c.answer(id, 'fetch').result.result.value;
const paused = (part) => c.event('Fetch.requestPaused', (p) => p.request.url.includes(part)).params;

// ── fulfilled ──────────────────────────────────────────────────────────────
c.call('Fetch.enable', { patterns: [{ urlPattern: '*/api*' }] });
{
    const id = ask(api + '/one', '{ method: "POST", body: "question", headers: { "x-from": "page" } }');
    const p = paused('/one');
    assert(p.request.method === 'POST' && p.request.postData === 'question' && p.request.headers['x-from'] === 'page',
           'what was asked: ' + JSON.stringify(p.request));
    c.call('Fetch.fulfillRequest', { requestId: p.requestId, responseCode: 201,
                                     responseHeaders: [{ name: 'content-type', value: 'application/json' }], body: btoa('{"ok":1}') });
    const r = got(id);
    assert(r.status === 201 && r.text === '{"ok":1}' && r.type === 'application/json', 'our answer: ' + JSON.stringify(r));

    const sent = c.event('Network.requestWillBeSent', (e) => e.requestId === p.networkId).params;
    assert(sent.request.url === api + '/one' && sent.type === 'Fetch', 'the request, told of');
    assert(c.event('Network.responseReceived', (e) => e.requestId === p.networkId).params.response.status === 201, 'and its response');
    c.event('Network.loadingFinished', (e) => e.requestId === p.networkId);
    const body = c.call('Network.getResponseBody', { requestId: p.networkId });
    assert(body.body === '{"ok":1}' && !body.base64Encoded, 'its body');
    assert(c.call('Network.getRequestPostData', { requestId: p.networkId }).postData === 'question', 'what was posted');
}

// ── failed, and let go ─────────────────────────────────────────────────────
{
    const id = ask(api + '/two');
    const p = paused('/two');
    c.call('Fetch.failRequest', { requestId: p.requestId, errorReason: 'AccessDenied' });
    assert(got(id).error === 'TypeError', 'fetch rejects as it does when the network fails');
    const failed = c.event('Network.loadingFailed', (e) => e.requestId === p.networkId).params;
    assert(failed.errorText === 'net::ERR_ACCESS_DENIED', 'with our reason: ' + failed.errorText);
    assert(c.ask('Fetch.continueRequest', { requestId: p.requestId }).error, 'a request is answered once');
}

// ── XMLHttpRequest goes the same way ───────────────────────────────────────
{
    const id = c.start('Runtime.evaluate', { awaitPromise: true, returnByValue: true, expression:
        `new Promise((done) => { const x = new XMLHttpRequest(); x.open('GET', ${JSON.stringify(api + '/three')}); x.onloadend = () => done(x.status + x.responseText); x.send(); })` });
    c.call('Fetch.fulfillRequest', { requestId: paused('/three').requestId, responseCode: 200, body: btoa('xhr') });
    assert(got(id) === '200xhr', 'an XMLHttpRequest answered');
}

// ── a resource, loaded for the client ──────────────────────────────────────
{
    const { resource } = c.call('Network.loadNetworkResource', { url: 'style.css', options: { disableCache: false, includeCredentials: false } });
    assert(resource.success && resource.httpStatusCode === 200, 'the sheet: ' + JSON.stringify(resource));
    const part = c.call('IO.read', { handle: resource.stream });
    const text = part.base64Encoded ? atob(part.data) : part.data;
    assert(text === c.value('fetch("style.css").then((r) => r.text())'), 'its text');
    c.call('IO.close', { handle: resource.stream });
    const none = c.call('Network.loadNetworkResource', { url: 'http://127.0.0.1:9/none' }).resource;
    assert(!none.success && none.netErrorName === 'net::ERR_FAILED' && !none.stream, 'one that is not there');
}

// ── not intercepted ────────────────────────────────────────────────────────
c.call('Fetch.disable');
{
    c.call('Network.emulateNetworkConditions', { offline: true, latency: 0, downloadThroughput: -1, uploadThroughput: -1 });
    assert(got(ask(api + '/four')).error === 'TypeError', 'offline');
    c.event('Network.loadingFailed', (e) => e.errorText === 'net::ERR_INTERNET_DISCONNECTED');
    c.call('Network.emulateNetworkConditions', { offline: false, latency: 0, downloadThroughput: -1, uploadThroughput: -1 });
}

// ── slowed, blocked, searched and sent again ───────────────────────────────
{
    assert(c.value('navigator.onLine') === true, 'online again');
    c.value('window.wire = [], addEventListener("offline", () => wire.push("offline")), addEventListener("online", () => wire.push("online")), 0');
    c.call('Network.emulateNetworkConditions', { offline: true, latency: 0, downloadThroughput: -1, uploadThroughput: -1 });
    until(() => c.value('wire.join() + navigator.onLine') === 'offlinefalse', 'the page is told');
    c.call('Network.emulateNetworkConditions', { offline: false, latency: 300, downloadThroughput: 4000, uploadThroughput: -1 });

    // The sheet's own bytes, at 4000 a second after 300 ms.
    c.events.length = 0;
    const text = got(ask('style.css')).text;
    const sent = c.event('Network.requestWillBeSent', (e) => e.request.url.endsWith('style.css')).params;
    const mine = (e) => e.requestId === sent.requestId;
    const response = c.event('Network.responseReceived', mine).params;
    const over = c.event('Network.loadingFinished', mine).params;
    assert(response.response.timing.sendEnd >= 250 && response.response.timing.requestTime >= sent.timestamp - 1, 'timing: ' + JSON.stringify(response.response.timing));
    assert(over.timestamp - response.timestamp >= text.length / 4000 * 0.8, 'the body came slowly: ' + (over.timestamp - response.timestamp));
    c.call('Network.emulateNetworkConditions', { offline: false, latency: 0, downloadThroughput: -1, uploadThroughput: -1 });

    const found = c.call('Network.searchInResponseBody', { requestId: sent.requestId, query: 'RGB\\(1,', isRegex: true }).result;
    assert(found.length === 1 && found[0].lineContent.includes('rgb(1, 2, 3)'), 'a line of the body: ' + JSON.stringify(found));

    c.events.length = 0;
    c.call('Network.replayXHR', { requestId: sent.requestId });
    c.event('Network.loadingFinished', (e) => e.requestId !== sent.requestId);

    c.call('Network.setBlockedURLs', { urls: ['style.css'] });
    c.events.length = 0;
    assert(got(ask('style.css')).error === 'TypeError', 'a blocked URL');
    const failed = c.event('Network.loadingFailed').params;
    assert(failed.errorText === 'net::ERR_BLOCKED_BY_CLIENT' && failed.blockedReason === 'inspector', 'and why: ' + JSON.stringify(failed));
    c.call('Network.setBlockedURLs', { urls: [] });
    assert(got(ask('style.css')).status === 200, 'and let through');
}

// ── a response's head, changed ─────────────────────────────────────────────
{
    c.call('Fetch.enable', { patterns: [{ urlPattern: '*/style.css', requestStage: 'Response' }] });
    const id = ask('style.css');
    const p = paused('/style.css');
    assert(p.responseStatusCode === 200, 'held once it has answered');
    c.call('Fetch.continueResponse', { requestId: p.requestId, responseCode: 206, responseHeaders: [{ name: 'content-type', value: 'text/x-ours' }] });
    const r = got(id);
    assert(r.status === 206 && r.type === 'text/x-ours' && r.text.includes('rgb(1, 2, 3)'), 'our head on its body: ' + JSON.stringify(r));
    c.call('Fetch.disable');
}

// ── WebSockets ─────────────────────────────────────────────────────────────
{
    const wss = new WebSocketServer({ port: 0 });
    wss.on('connection', (ws) => { ws.onmessage = (e) => ws.send(typeof e.data === 'string' ? e.data.toUpperCase() : e.data); });
    const url = 'ws://127.0.0.1:' + wss.address().port + '/chat';
    c.value(`window.socket = new WebSocket(${JSON.stringify(url)}), socket.onopen = () => socket.send('hello'), 0`);
    const { requestId } = c.event('Network.webSocketCreated', (e) => e.url === url).params;
    const mine = (e) => e.requestId === requestId;
    c.event('Network.webSocketWillSendHandshakeRequest', mine);
    assert(c.event('Network.webSocketHandshakeResponseReceived', mine).params.response.status === 101, 'it is open');
    assert(c.event('Network.webSocketFrameSent', mine).params.response.payloadData === 'hello', 'what the page sent');
    assert(c.event('Network.webSocketFrameReceived', mine).params.response.payloadData === 'HELLO', 'and got');
    c.value('socket.send(new Uint8Array([1, 2, 255])), 0');
    const bytes = c.event('Network.webSocketFrameReceived', (e) => mine(e) && e.response.opcode === 2).params.response;
    assert(bytes.payloadData === btoa('\x01\x02\xff'), 'bytes, in base64');
    c.value('socket.close(), 0');
    c.event('Network.webSocketClosed', mine);
    wss.close();
}

// ── what the engine loads ──────────────────────────────────────────────────
{
    c.events.length = 0;
    c.call('Page.reload');
    const doc = c.event('Network.responseReceived', (e) => e.type === 'Document').params;
    assert(c.call('Network.getResponseBody', { requestId: doc.requestId }).body.includes('<h1>Fixture</h1>'), 'the document');
    const script = c.event('Network.responseReceived', (e) => e.type === 'Script' && e.response.url.endsWith('page.js')).params;
    assert(c.call('Network.getResponseBody', { requestId: script.requestId }).body.includes('page is up'), 'its script');
    c.event('Network.responseReceived', (e) => e.type === 'Stylesheet' && e.response.url.endsWith('style.css'));
}

// ── and answering for it ───────────────────────────────────────────────────
{
    c.event('Page.loadEventFired');
    c.call('Fetch.enable', { patterns: [{ resourceType: 'Document' }, { urlPattern: '*/style.css' },
                                        { urlPattern: '*/page.js', resourceType: 'Script' }, { urlPattern: '*/pixel.png' }] });
    c.events.length = 0;
    c.call('Page.reload');
    const doc = c.event('Fetch.requestPaused', (p) => p.resourceType === 'Document').params;
    const sent = c.event('Network.requestWillBeSent', (e) => e.requestId === doc.networkId).params;
    assert(sent.type === 'Document' && sent.loaderId === sent.requestId, 'the navigation, before it is made: ' + JSON.stringify(sent));

    // Held: what is not the page's is answered, and a script waits for it.
    const later = c.start('Runtime.evaluate', { expression: '6 * 7', returnByValue: true });
    assert(c.call('Browser.getVersion').protocolVersion === '1.3', 'the browser answers meanwhile');
    assert(c.call('Target.getTargets').targetInfos.some((t) => t.type === 'page'), 'and its targets');
    assert(Array.isArray(c.call('Network.getCookies').cookies), 'and its cookies');
    assert(!c.replies.has(later), 'the page does not yet');
    c.call('Fetch.continueRequest', { requestId: doc.requestId });

    const sheet = paused('/style.css');
    assert(sheet.resourceType === 'Stylesheet', 'the sheet: ' + sheet.resourceType);
    c.call('Fetch.failRequest', { requestId: sheet.requestId, errorReason: 'BlockedByClient' });

    const script = paused('/page.js');
    const ours = "document.getElementById('count').textContent = 'ours';";
    c.call('Fetch.fulfillRequest', { requestId: script.requestId, responseCode: 200, body: btoa(ours) });
    assert(c.ask('Fetch.continueRequest', { requestId: script.requestId }).error, 'a load is answered once');

    c.event('Page.loadEventFired');
    assert(c.answer(later, 'Runtime.evaluate').result.result.value === 42, 'what waited is answered');
    assert(c.value("document.getElementById('count').textContent") === 'ours', 'our script ran in its place');
    const failed = c.event('Network.loadingFailed', (e) => e.requestId === sheet.networkId).params;
    assert(failed.errorText === 'net::ERR_BLOCKED_BY_CLIENT', 'the sheet failed as we said: ' + failed.errorText);
    c.event('Network.loadingFinished', (e) => e.requestId === script.networkId);
    assert(c.call('Network.getResponseBody', { requestId: script.networkId }).body === ours, 'the body is ours');

    // A picture there is no file of, read on a thread of its own.
    const png = 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==';
    const id = c.start('Runtime.evaluate', { awaitPromise: true, returnByValue: true, expression:
        `new Promise((done) => { const i = document.createElement('img'); i.onload = () => done(i.naturalWidth); i.onerror = () => done('error'); i.src = 'pixel.png'; document.body.append(i); })` });
    c.call('Fetch.fulfillRequest', { requestId: paused('/pixel.png').requestId, responseCode: 200,
                                     responseHeaders: [{ name: 'Content-Type', value: 'image/png' }], body: png });
    assert(got(id) === 1, 'the picture is ours');
    c.call('Fetch.disable');
}

c.ws.close();
served.stop();
console.log('PASS test_cdp_network');
