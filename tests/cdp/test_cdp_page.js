// Driving a page over the protocol: evaluate and remote objects, the console,
// the DOM and its events, styles, accessibility, input, screenshots,
// navigation, emulation, profiling.

const { launch, page, until, fixture } = require('./cdp_client.js');

const served = launch(fixture);
const c = page(served);

// ── Runtime ────────────────────────────────────────────────────────────────
{
    const logged = c.event('Runtime.consoleAPICalled', (p) => p.args[0].value === 'page is up').params;
    assert(logged.type === 'log' && logged.args[1].preview.properties[0].value === '42', 'what was logged before we came, with a preview');
    const context = c.event('Runtime.executionContextCreated').params.context;
    assert(context.auxData.isDefault, 'the default context');

    assert(c.value('document.title') === 'DevTools fixture', 'evaluate');
    assert(c.value('await Promise.resolve(7)') === 7, 'a top-level await');
    assert(c.value('({ a: [1, null, "x"], b: { c: true } })').b.c === true, 'by value');
    const nan = c.call('Runtime.evaluate', { expression: 'NaN' }).result;
    assert(nan.unserializableValue === 'NaN', 'a number JSON has no form for');

    const thrown = c.call('Runtime.evaluate', { expression: 'throw new TypeError("no")' });
    assert(thrown.exceptionDetails.exception.className === 'TypeError' &&
           thrown.exceptionDetails.exception.description.includes('no'), 'an exception: ' + JSON.stringify(thrown));

    const map = c.call('Runtime.evaluate', { expression: 'new Map([["k", 1]])' }).result;
    assert(map.subtype === 'map' && map.description === 'Map(1)', 'a remote object: ' + JSON.stringify(map));
    const sum = c.call('Runtime.callFunctionOn', {
        objectId: map.objectId, returnByValue: true, awaitPromise: true,
        functionDeclaration: 'async function (x, o) { return this.size + x + o.get("k"); }',
        arguments: [{ value: 10 }, { objectId: map.objectId }] });
    assert(sum.result.value === 12, 'callFunctionOn, its this and its arguments');
    c.call('Runtime.releaseObject', { objectId: map.objectId });
    assert(c.ask('Runtime.getProperties', { objectId: map.objectId }).error, 'a released object is gone');

    const object = c.call('Runtime.evaluate', { expression: '({ x: 1, get y() { return 2; } })' }).result;
    const props = c.call('Runtime.getProperties', { objectId: object.objectId, ownProperties: true }).result;
    assert(props.find((p) => p.name === 'x').value.value === 1 && props.find((p) => p.name === 'y').get.type === 'function', 'properties');

    c.call('Runtime.addBinding', { name: 'tell' });
    c.value('tell("hello"), 0');
    assert(c.event('Runtime.bindingCalled').params.payload === 'hello', 'a binding');
    c.value('setTimeout(() => { throw new Error("later"); }, 0), 0');
    c.event('Runtime.exceptionThrown', (p) => p.exceptionDetails.exception.description.includes('later'));
}

// ── DOM, CSS, Accessibility ────────────────────────────────────────────────
const root = c.call('DOM.getDocument', { depth: -1 }).root;
const find = (selector) => c.call('DOM.querySelector', { nodeId: root.nodeId, selector }).nodeId;
{
    assert(root.nodeName === '#document' && root.children.length > 0, 'the document');
    const button = find('#add');
    const node = c.call('DOM.describeNode', { nodeId: button }).node;
    assert(node.localName === 'button' && node.attributes.join() === 'id,add', 'a node');
    assert(c.call('DOM.getOuterHTML', { nodeId: button }).outerHTML.includes('Add'), 'its HTML');
    assert(c.call('DOM.querySelectorAll', { nodeId: root.nodeId, selector: 'li' }).nodeIds.length === 2, 'two items');
    assert(find('#missing') === 0, 'nothing found is node 0');

    const object = c.call('DOM.resolveNode', { nodeId: button }).object;
    assert(object.subtype === 'node' && object.description === 'button#add', 'a node as an object');
    assert(c.call('DOM.requestNode', { objectId: object.objectId }).nodeId === button, 'and back');
    const box = c.call('DOM.getBoxModel', { nodeId: button }).model;
    assert(box.width === 100 && box.height === 40 && box.border[0] === 300 && box.border[1] === 20, 'its box: ' + JSON.stringify(box));

    const count = find('#count');
    const computed = c.call('CSS.getComputedStyleForNode', { nodeId: count }).computedStyle;
    assert(computed.find((p) => p.name === 'color').value === 'rgb(200, 0, 0)', 'computed style');
    const matched = c.call('CSS.getMatchedStylesForNode', { nodeId: count }).matchedCSSRules.map((m) => m.rule.selectorList.text);
    assert(matched.join() === 'p,.big', 'the matching rules, weakest first: ' + matched);

    const ax = c.call('Accessibility.getFullAXTree').nodes;
    assert(ax[0].role.value === 'RootWebArea', 'the tree has its root');
    assert(ax.some((n) => !n.ignored && n.role.value === 'button' && n.name.value === 'Add'), 'and a button by name');
    const named = c.call('Accessibility.queryAXTree', { nodeId: root.nodeId, accessibleName: 'Your name', role: 'textbox' }).nodes;
    assert(named.length === 1 && named[0].backendDOMNodeId === find('#name'), 'a field by its label');
}

// ── Input, and the DOM events it brings ────────────────────────────────────
const mouse = (type, x, y, more = {}) => c.call('Input.dispatchMouseEvent', { type, x, y, button: 'left', clickCount: 1, ...more });
{
    mouse('mouseMoved', 350, 40, { button: 'none' });
    mouse('mousePressed', 350, 40);
    mouse('mouseReleased', 350, 40);
    assert(c.value('document.getElementById("count").textContent') === '1', 'a click');
    assert(c.value('trusted') === true, 'which the page trusts');
    const inserted = c.event('DOM.childNodeInserted', (p) => p.node.localName === 'li').params;
    assert(inserted.node.attributes.join() === 'class,added', 'the item it added, told of');

    c.call('DOM.focus', { nodeId: find('#name') });
    for (const ch of 'hi') {
        const key = { key: ch, code: 'Key' + ch.toUpperCase(), windowsVirtualKeyCode: ch.toUpperCase().charCodeAt(0) };
        c.call('Input.dispatchKeyEvent', { type: 'keyDown', text: ch, ...key });
        c.call('Input.dispatchKeyEvent', { type: 'keyUp', ...key });
    }
    c.call('Input.insertText', { text: ' there' });
    assert(c.value('document.getElementById("name").value') === 'hi there', 'typed text');
    c.call('Input.dispatchKeyEvent', { type: 'rawKeyDown', key: 'Backspace', code: 'Backspace' });
    c.call('Input.dispatchKeyEvent', { type: 'keyUp', key: 'Backspace', code: 'Backspace' });
    assert(c.value('document.getElementById("name").value') === 'hi ther', 'a key that edits');

    c.call('DOM.setFileInputFiles', { nodeId: find('#file'), files: [fixture + '/style.css'] });
    assert(c.value('document.getElementById("file").files[0].name') === 'style.css', 'a file chosen');

    mouse('mouseWheel', 200, 200, { button: 'none', deltaX: 0, deltaY: 240 });
    until(() => c.value('window.scrollY') > 0, 'the wheel to scroll');
    c.value('window.scrollTo(0, 0), 0');
    c.call('DOM.scrollIntoViewIfNeeded', { nodeId: find('#end') });
    const y = c.value('document.getElementById("end").getBoundingClientRect().top');
    assert(y >= 0 && y < c.value('innerHeight'), 'scrolled into view: ' + y);
    c.value('window.scrollTo(0, 0), 0');
}

// ── Page ───────────────────────────────────────────────────────────────────
const pngSize = (base64) => {
    const head = Uint8Array.from(atob(base64.slice(0, 64)), (ch) => ch.charCodeAt(0));
    const at = (i) => ((head[i] << 24) | (head[i + 1] << 16) | (head[i + 2] << 8) | head[i + 3]) >>> 0;
    assert(head[1] === 0x50 && head[2] === 0x4e, 'a png');
    return [at(16), at(20)];
};
{
    const metrics = c.call('Page.getLayoutMetrics');
    const view = metrics.cssLayoutViewport, content = metrics.cssContentSize;
    assert(content.height > 3000 && view.clientWidth > 0, 'the page is taller than the view');
    const ratio = c.value('devicePixelRatio');
    const whole = pngSize(c.call('Page.captureScreenshot', { format: 'png' }).data);
    assert(whole[0] === Math.round(view.clientWidth * ratio) && whole[1] === Math.round(view.clientHeight * ratio), 'the view: ' + whole);
    const part = pngSize(c.call('Page.captureScreenshot', { clip: { x: 300, y: 20, width: 100, height: 40, scale: 1 } }).data);
    assert(part[0] === Math.round(100 * ratio) && part[1] === Math.round(40 * ratio), 'a clip: ' + part);
    const long = pngSize(c.call('Page.captureScreenshot', { captureBeyondViewport: true }).data);
    assert(Math.abs(long[1] - content.height * ratio) <= 2, 'the whole page: ' + long + ' of ' + content.height);
    assert(c.value('scrollY') === 0, 'which is put back where it was');

    const frameId = c.call('Page.getFrameTree').frameTree.frame.id;
    const world = c.call('Page.createIsolatedWorld', { frameId, worldName: 'tools' }).executionContextId;
    assert(c.call('Runtime.evaluate', { contextId: world, expression: '3', returnByValue: true }).result.value === 3, 'another world');

    c.call('Page.setLifecycleEventsEnabled', { enabled: true });
    c.call('Page.addScriptToEvaluateOnNewDocument', { source: 'window.fromClient = "first";' });
    c.events.length = 0;
    c.call('Page.reload');
    c.event('Page.frameNavigated');
    c.event('Page.loadEventFired');
    c.event('Page.lifecycleEvent', (p) => p.name === 'networkIdle');
    assert(c.value('early') === 'first', 'our script ran before the page\'s');
    assert(c.value('typeof tell') === 'function', 'the binding outlives the document');
    assert(c.ask('DOM.describeNode', { nodeId: root.nodeId }).error, 'its nodes do not');

    c.events.length = 0;
    const gone = c.call('Page.navigate', { url: 'bro://app/index.html?again' });
    assert(gone.loaderId && !gone.errorText, 'a navigation: ' + JSON.stringify(gone));
    c.event('Page.lifecycleEvent', (p) => p.name === 'load' && p.loaderId === gone.loaderId);
    assert(c.call('Page.navigate', { url: 'https://example.com/' }).errorText, 'the web is refused');
    assert(c.call('Page.navigate', { url: 'bro://app/none.html' }).errorText, 'and a page there is not');

    // Markup in place of the page, in the same realm, its listeners gone.
    c.value('window.kept = 1, window.loads = 0, addEventListener("load", () => { loads += 100; }), 0');
    c.events.length = 0;
    c.call('Page.setDocumentContent', { frameId, html: '<!DOCTYPE html><title>New</title><p id="p">one</p>' +
        '<script>window.ran = document.getElementById("p").textContent; addEventListener("load", () => { loads++; });</script>' });
    c.event('Page.loadEventFired');
    c.event('Page.lifecycleEvent', (p) => p.name === 'load');
    assert(c.value('[document.title, ran, kept, loads, document.compatMode, document.readyState].join()') ===
        'New,one,1,1,CSS1Compat,complete', 'new content');

    // As Playwright's setContent does it.
    c.events.length = 0;
    c.value('document.open(), document.write("<p>a</p>"), document.write("<b>b", "c</b>"), document.close(), 0');
    c.event('Page.loadEventFired');
    assert(c.value('document.body.innerHTML') === '<p>a</p><b>bc</b>', 'written: ' + c.value('document.body.innerHTML'));

    // The app's own page by its file; a file elsewhere is another app's.
    const asUrl = (path) => 'file://' + (path[0] === '/' ? '' : '/') + encodeURI(path.replace(/\\/g, '/'));
    const full = require('path').resolve(fixture);
    c.events.length = 0;
    const byFile = c.call('Page.navigate', { url: asUrl(full + '/index.html') });
    assert(byFile.loaderId && !byFile.errorText, 'a file: URL: ' + JSON.stringify(byFile));
    c.event('Page.lifecycleEvent', (p) => p.name === 'load' && p.loaderId === byFile.loaderId);
    assert(c.value('document.title') === 'DevTools fixture', 'the page is back');
    assert(c.call('Page.navigate', { url: asUrl(full + '/../../test_cdp_page.js') }).errorText === 'net::ERR_ACCESS_DENIED',
        'a file outside the app is refused');

    c.call('Audits.enable');
    c.call('WebMCP.enable');
    assert(c.ask('Audits.nothing').error.code === -32601, 'a method there is not');
}

// ── Emulation, Performance, Profiler ───────────────────────────────────────
{
    c.call('Emulation.setDeviceMetricsOverride', { width: 640, height: 480, deviceScaleFactor: 2, mobile: false });
    assert(c.value('[innerWidth, innerHeight, devicePixelRatio].join()') === '640,480,2', 'the viewport');
    c.call('Emulation.clearDeviceMetricsOverride');
    const heading = 'getComputedStyle(document.querySelector("h1")).color';
    const was = c.value(heading);
    // Light, since the machine's own scheme may be dark and that rule comes last.
    c.call('Emulation.setEmulatedMedia', { media: 'print', features: [{ name: 'prefers-color-scheme', value: 'light' }] });
    assert(c.value(heading) === 'rgb(0, 0, 255)', 'printed: ' + c.value(heading));
    c.call('Emulation.setEmulatedMedia', { media: '', features: [{ name: 'prefers-color-scheme', value: 'dark' }] });
    assert(c.value(heading) === 'rgb(0, 255, 0)', 'dark: ' + c.value(heading));
    c.call('Emulation.setEmulatedMedia', { media: '', features: [] });
    assert(c.value(heading) === was, 'and as it was');

    c.call('Emulation.setUserAgentOverride', { userAgent: 'a tablet' });
    assert(c.value('navigator.userAgent') === 'a tablet', 'the user agent: ' + c.value('navigator.userAgent'));
    c.call('Emulation.setCPUThrottlingRate', { rate: 1 });
    assert(c.ask('Emulation.setCPUThrottlingRate', { rate: 4 }).error, 'no slowing down');

    c.call('Input.dispatchTouchEvent', { type: 'touchStart', touchPoints: [{ x: 350, y: 40 }] });
    c.call('Input.dispatchTouchEvent', { type: 'touchEnd', touchPoints: [] });
    until(() => c.value('document.getElementById("count").textContent') === '1', 'a tap to click');

    const heap = c.call('Performance.getMetrics').metrics.find((m) => m.name === 'JSHeapUsedSize');
    assert(heap.value > 0, 'the heap');
    c.call('Profiler.enable');
    c.call('Profiler.start');
    c.value('(() => { const end = performance.now(); let n = 0; for (let i = 0; i < 3e6; i++) n += Math.sqrt(i); return n > end; })()');
    const profile = c.call('Profiler.stop').profile;
    assert(profile.nodes[0].callFrame.functionName === '(root)' && profile.samples.length === profile.timeDeltas.length, 'a profile');

    // A trace, as puppeteer takes one: a stream read to its end.
    c.call('Tracing.start', { transferMode: 'ReturnAsStream' });
    c.value('(() => { let n = 0; for (let i = 0; i < 3e6; i++) n += Math.sqrt(i); return n; })()');
    c.call('Tracing.end');
    const handle = c.event('Tracing.tracingComplete').params.stream;
    let trace = '';
    for (;;) {
        const part = c.call('IO.read', { handle });
        trace += part.data;
        if (part.eof) break;
    }
    c.call('IO.close', { handle });
    assert(JSON.parse(trace).traceEvents.length > 0, 'a trace');

    // A screencast: the page as it is, and again once it has changed.
    c.events.length = 0;
    c.call('Page.startScreencast', { format: 'png', maxWidth: 320 });
    const shown = c.event('Page.screencastFrame').params;
    assert(pngSize(shown.data)[0] <= 320 && shown.metadata.deviceWidth > 0, 'a frame: ' + JSON.stringify(shown.metadata));
    c.call('Page.screencastFrameAck', { sessionId: shown.sessionId });
    c.value('document.body.style.background = "rgb(0, 90, 200)", 0');
    const next = c.event('Page.screencastFrame', (p) => p.sessionId > shown.sessionId).params;
    assert(next.data !== shown.data, 'the change');
    c.call('Page.stopScreencast');

    // A PDF, whole and as a stream; the page is told, and is as it was after.
    c.value('window.told = [], addEventListener("beforeprint", () => told.push("before")), ' +
        'addEventListener("afterprint", () => told.push("after")), 0');
    const pdf = atob(c.call('Page.printToPDF', { paperWidth: 5, paperHeight: 4 }).data);
    assert(pdf.startsWith('%PDF-') && /MediaBox\s*\[\s*0 0 360 288\s*\]/.test(pdf), 'a pdf of the size asked for');
    assert(c.value('told.join()') === 'before,after', 'the page was told');
    const { stream } = c.call('Page.printToPDF', { transferMode: 'ReturnAsStream' });
    const start = c.call('IO.read', { handle: stream, size: 5 });
    assert(start.base64Encoded && atob(start.data) === '%PDF-' && !start.eof, 'its first bytes');
    c.call('IO.close', { handle: stream });
    assert(c.ask('Page.printToPDF', { pageRanges: '1' }).error, 'what it cannot do is said');

    c.call('Storage.setCookies', { cookies: [{ name: 'a', value: '1', url: 'bro://app/' }, { name: 'b', value: '2', domain: 'app', path: '/' }] });
    assert(c.value('document.cookie') === 'a=1; b=2', 'cookies the page reads: ' + c.value('document.cookie'));
    assert(c.call('Network.getCookies').cookies.map((k) => k.name + k.session).join() === 'atrue,btrue', 'and we do');
    assert(c.ask('Network.setCookie', { name: 'c', value: '3', domain: 'example.com' }).error, 'none for another site');
    c.call('Network.deleteCookies', { name: 'a' });
    assert(c.value('document.cookie') === 'b=2', 'one gone');
    c.call('Storage.clearCookies');
    assert(c.value('document.cookie') === '', 'and all');

    const takeHeap = () => {
        c.events.length = 0;
        c.call('HeapProfiler.takeHeapSnapshot', { reportProgress: false });
        return JSON.parse(c.events.filter((e) => e.method === 'HeapProfiler.addHeapSnapshotChunk').map((e) => e.params.chunk).join(''));
    };
    c.value('class HeapNamed {}; window.heapKept = { far: [0, new HeapNamed()], map: new Map([["k", new HeapNamed()]]) }, 0');
    // Every HeapNamed's id, by what holds it.
    const held = (s) => {
        const out = {}, { nodes, edges, strings } = s;
        for (let i = 0; i < edges.length; i += 3) {
            const to = edges[i + 2];
            if (/^HeapNamed/.test(strings[nodes[to + 1]])) out[edges[i] === 1 ? edges[i + 1] : strings[edges[i + 1]]] = nodes[to + 2];
        }
        return out;
    };
    const snapshot = takeHeap(), first = held(snapshot), again = held(takeHeap());
    assert(first[1] && first['get("k")'], 'an element and a Map\'s value: ' + JSON.stringify(first));
    assert(first[1] === again[1] && first['get("k")'] === again['get("k")'], 'the same objects have the same ids');
    const fields = snapshot.snapshot.meta.node_fields.length;
    assert(snapshot.nodes.length === snapshot.snapshot.node_count * fields, 'every node');
    assert(snapshot.edges.length === snapshot.snapshot.edge_count * 3, 'and every edge');
    let edges = 0;
    for (let i = 4; i < snapshot.nodes.length; i += fields) edges += snapshot.nodes[i];
    assert(edges === snapshot.snapshot.edge_count, 'each edge some node\'s');
}

c.ws.close();
served.stop();
console.log('PASS test_cdp_page');
