// Browser contexts over the protocol: pages whose cookies and storage are
// neither the app's nor another context's, gone when the context is.

const { launch, connect, page, until, fixture } = require('./cdp_client.js');

const served = launch(fixture);
const app = page(served);
const b = connect(served.browser);
b.call('Target.setAutoAttach', { autoAttach: true, waitForDebuggerOnStart: true, flatten: true });

// A context with a page in it, as Playwright's newContext and newPage make them.
const made = () => {
    const { browserContextId } = b.call('Target.createBrowserContext', { disposeOnDetach: true });
    const { targetId } = b.call('Target.createTarget', { url: 'about:blank', browserContextId });
    const attached = b.events.find((e) => e.method === 'Target.attachedToTarget' && e.params.targetInfo.targetId === targetId);
    assert(attached, 'attached before the answer');
    assert(attached.params.targetInfo.browserContextId === browserContextId, 'which says its context');
    const s = attached.params.sessionId;
    b.call('Page.enable', {}, s);
    b.call('Page.navigate', { url: 'bro://app/index.html' }, s);
    until(() => b.events.some((e) => e.sessionId === s && e.method === 'Page.loadEventFired') &&
                b.value('document.title', s) === 'DevTools fixture', 'the page');
    return { browserContextId, targetId, s };
};

const one = made(), two = made();
assert(b.call('Target.getBrowserContexts').browserContextIds.length === 2, 'two of them');

// ── storage ────────────────────────────────────────────────────────────────
const keep = (text) => `localStorage.setItem("k", ${JSON.stringify(text)}), sessionStorage.setItem("k", ${JSON.stringify(text)}), ` +
    `document.cookie = "k=" + ${JSON.stringify(text)}, 0`;
const kept = '[localStorage.getItem("k"), sessionStorage.getItem("k"), document.cookie].join()';
{
    const before = app.value(kept);
    b.value(keep('one'), one.s);
    assert(b.value(kept, one.s) === 'one,one,k=one', 'its own: ' + b.value(kept, one.s));
    assert(b.value(kept, two.s) === ',,', 'not the other\'s: ' + b.value(kept, two.s));
    assert(app.value(kept) === before, 'nor the app\'s: ' + app.value(kept));
}

// ── cookies by context ─────────────────────────────────────────────────────
{
    const names = (browserContextId) => b.call('Storage.getCookies', { browserContextId }).cookies.map((k) => k.name + '=' + k.value).join();
    assert(names(one.browserContextId) === 'k=one' && names(two.browserContextId) === '', 'read by context');
    b.call('Storage.setCookies', { browserContextId: two.browserContextId, cookies: [{ name: 'c', value: '2', url: 'bro://app/' }] });
    assert(b.value('document.cookie', two.s) === 'c=2', 'set by context: ' + b.value('document.cookie', two.s));
    assert(b.value('document.cookie', one.s) === 'k=one', 'in that one alone');
    b.call('Storage.clearCookies', { browserContextId: one.browserContextId });
    assert(b.value('document.cookie', one.s) === '' && b.value('document.cookie', two.s) === 'c=2', 'cleared by context');
    assert(b.ask('Storage.getCookies', { browserContextId: 'none' }).error, 'a context there is not');
}

// ── settings a page has to itself ──────────────────────────────────────────
{
    b.call('Browser.grantPermissions', { browserContextId: one.browserContextId, permissions: ['geolocation'] });
    b.call('Emulation.setGeolocationOverride', { latitude: 1, longitude: 2, accuracy: 3 }, one.s);
    const state = 'navigator.permissions.query({ name: "geolocation" }).then((s) => s.state)';
    assert(b.value(state, one.s) === 'granted' && b.value('navigator.geolocation', two.s) === undefined, 'a place for one');

    const dark = 'matchMedia("(prefers-color-scheme: dark)").matches';
    b.call('Emulation.setEmulatedMedia', { media: '', features: [{ name: 'prefers-color-scheme', value: 'dark' }] }, one.s);
    b.call('Emulation.setEmulatedMedia', { media: '', features: [{ name: 'prefers-color-scheme', value: 'light' }] }, two.s);
    assert(b.value(dark, one.s) === true && b.value(dark, two.s) === false, 'a colour scheme each');

    const asked = 'fetch("style.css").then(() => "answered", () => "failed")';
    b.call('Network.emulateNetworkConditions', { offline: true, latency: 0, downloadThroughput: -1, uploadThroughput: -1 }, one.s);
    assert(b.value(asked, one.s) === 'failed' && b.value(asked, two.s) === 'answered', 'one is offline');
}

// ── a page of the client's own making ──────────────────────────────────────
{
    const { targetId } = b.call('Target.createTarget', { url: 'about:blank', browserContextId: two.browserContextId });
    const s = b.events.find((e) => e.method === 'Target.attachedToTarget' && e.params.targetInfo.targetId === targetId).params.sessionId;
    const url = 'data:text/html,<title>made</title><p id=p>a%20b</p><script>document.body.dataset.ran = 1</script>';
    assert(!b.call('Page.navigate', { url }, s).errorText, 'a data: URL is a page');
    until(() => b.value('document.title', s) === 'made', 'its document');
    assert(b.value('document.querySelector("#p").textContent + document.body.dataset.ran', s) === 'a b1', 'its text and script');
    assert(b.value('location.href', s) === url, 'at its URL: ' + b.value('location.href', s));
    assert(b.value('location.protocol + document.cookie', s) === 'data:c=2', 'in its context');
    assert(b.call('Page.getNavigationHistory', {}, s).entries.length === 2, 'in its history');
    assert(b.call('Page.navigate', { url: 'data:application/zip,x' }, s).errorText, 'what is no page is refused');
    // A page cannot do it: the web gives a data: page an origin of its own.
    b.value('location.href = "data:text/html,<title>other</title>", 0', two.s);
    b.value('new Promise((r) => setTimeout(r, 50))', two.s);
    assert(b.value('document.title', two.s) === 'DevTools fixture', 'a page may not');
    b.call('Target.closeTarget', { targetId });
}

// ── the end of them ────────────────────────────────────────────────────────
{
    b.call('Target.disposeBrowserContext', { browserContextId: one.browserContextId });
    assert(b.events.some((e) => e.method === 'Target.detachedFromTarget' && e.params.sessionId === one.s), 'its page went first');
    assert(b.ask('Target.createTarget', { url: 'about:blank', browserContextId: one.browserContextId }).error, 'it is no more');
    assert(b.ask('Target.disposeBrowserContext', { browserContextId: one.browserContextId }).error, 'nor closed twice');
    assert(b.value('document.cookie', two.s) === 'c=2', 'the other goes on');

    // The rest go with the client that made them.
    b.ws.close();
    const again = connect(served.browser);
    until(() => again.call('Target.getTargets').targetInfos.length === 1, 'its pages to close');
    assert(again.call('Target.getBrowserContexts').browserContextIds.length === 0, 'and its contexts');
    assert(app.value('1 + 1') === 2, 'the app is still there');
    again.ws.close();
}

app.ws.close();
served.stop();
console.log('PASS test_cdp_contexts');
