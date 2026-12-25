// A page's history over the protocol, the place a client says it is, and drags
// a client carries itself.

const { launch, page, until, fixture } = require('./cdp_client.js');

const served = launch(fixture);
const c = page(served);
const history = () => c.call('Page.getNavigationHistory');
const paths = () => history().entries.map((e) => e.url.replace('bro://app/', '')).join(' ');

// ── history ────────────────────────────────────────────────────────────────
{
    const start = history();
    assert(start.currentIndex === 0 && start.entries.length === 1, 'one page so far: ' + JSON.stringify(start));
    assert(start.entries[0].title === 'DevTools fixture', 'by its title: ' + start.entries[0].title);

    c.value('window.states = [], addEventListener("popstate", (e) => states.push(e.state)), history.pushState(1, "", "?one"), 0');
    const pushed = history();
    assert(pushed.currentIndex === 1 && pushed.entries[1].url.endsWith('?one'), 'an entry of the page\'s own: ' + JSON.stringify(pushed));
    assert(pushed.entries[0].id === start.entries[0].id, 'the first keeps its id');

    // Within the document: no load, and the page hears of it.
    c.events.length = 0;
    c.call('Page.navigateToHistoryEntry', { entryId: pushed.entries[0].id });
    c.event('Page.navigatedWithinDocument');
    until(() => c.value('states.length') === 1, 'popstate');
    assert(history().currentIndex === 0, 'back');
    assert(!c.events.some((e) => e.method === 'Page.frameStartedLoading'), 'without a load');

    // To another document and back, which are loads.
    c.events.length = 0;
    c.call('Page.navigate', { url: 'bro://app/index.html?two' });
    c.event('Page.loadEventFired');
    const two = history();
    assert(two.currentIndex === 1 && two.entries.length === 2 && two.entries[1].url.endsWith('?two'),
        'a navigation drops what was ahead: ' + paths());
    c.events.length = 0;
    c.call('Page.navigateToHistoryEntry', { entryId: two.entries[0].id });
    c.event('Page.loadEventFired');
    assert(history().currentIndex === 0 && history().entries.length === 2, 'back, with what is ahead kept: ' + paths());
    assert(c.value('typeof states') === 'undefined', 'the document is a new one');

    c.events.length = 0;
    c.call('Page.reload');
    c.event('Page.loadEventFired');
    assert(history().entries.length === 2, 'a reload adds nothing: ' + paths());
    assert(c.ask('Page.navigateToHistoryEntry', { entryId: 987654 }).error, 'an entry there is not');

    c.call('Page.resetNavigationHistory');
    assert(history().entries.length === 1, 'the rest forgotten');
}

// ── geolocation ────────────────────────────────────────────────────────────
{
    const where = '(new Promise((done) => navigator.geolocation.getCurrentPosition(' +
        '(p) => done([p.coords.latitude, p.coords.longitude, p.coords.altitude].join()), (e) => done("error " + e.code))))';
    const state = 'navigator.permissions.query({ name: "geolocation" }).then((s) => s.state)';
    assert(c.value('navigator.geolocation') === undefined, 'bro has none of its own');

    c.call('Emulation.setGeolocationOverride', { latitude: 59.95, longitude: 30.25, accuracy: 10 });
    assert(c.value(where) === 'error 1', 'not granted: ' + c.value(where));
    c.call('Browser.grantPermissions', { origin: 'bro://app', permissions: ['geolocation'] });
    assert(c.value(state) === 'granted', 'the page is told: ' + c.value(state));
    assert(c.value(where) === '59.95,30.25,', 'where we said: ' + c.value(where));

    c.value('window.seen = [], navigator.geolocation.watchPosition((p) => seen.push(p.coords.latitude)), 0');
    until(() => c.value('seen.length') === 1, 'the first of a watch');
    c.call('Emulation.setGeolocationOverride', { latitude: 1, longitude: 2, accuracy: 10 });
    until(() => c.value('seen.join()') === '59.95,1', 'the watch to see it move');

    c.call('Emulation.setGeolocationOverride', {});
    assert(c.value(where) === 'error 2', 'unavailable: ' + c.value(where));
    assert(c.ask('Emulation.setGeolocationOverride', { latitude: 91, longitude: 0, accuracy: 1 }).error, 'a place there is not');
    c.call('Browser.resetPermissions');
    c.call('Emulation.clearGeolocationOverride');
    assert(c.value('navigator.geolocation') === undefined, 'and gone again');
}

// ── drags ──────────────────────────────────────────────────────────────────
{
    c.value(`(() => {
        window.told = [];
        const box = (id, left) => {
            const el = document.createElement('div');
            el.id = id;
            el.style.cssText = 'position:fixed;top:100px;width:80px;height:80px;background:#888;left:' + left + 'px';
            document.body.append(el);
            return el;
        };
        const from = box('from', 500), to = box('to', 700);
        from.draggable = true;
        from.addEventListener('dragstart', (e) => { e.dataTransfer.setData('text/plain', 'cargo'); e.dataTransfer.effectAllowed = 'move'; });
        from.addEventListener('dragend', () => told.push('end'));
        to.addEventListener('dragenter', () => told.push('enter'));
        to.addEventListener('dragover', (e) => e.preventDefault());
        to.addEventListener('drop', (e) => { e.preventDefault(); told.push('drop ' + e.dataTransfer.getData('text/plain')); });
    })()`);
    const mouse = (type, x) => c.call('Input.dispatchMouseEvent',
        { type, x, y: 140, button: type === 'mouseMoved' ? 'none' : 'left', clickCount: 1 });
    const drag = (type, data) => c.call('Input.dispatchDragEvent', { type, x: 740, y: 140, data });

    c.call('Input.setInterceptDrags', { enabled: true });
    mouse('mouseMoved', 540);
    mouse('mousePressed', 540);
    mouse('mouseMoved', 560);
    const { data } = c.event('Input.dragIntercepted').params;
    assert(data.items.length === 1 && data.items[0].mimeType === 'text/plain' && data.items[0].data === 'cargo' &&
           data.dragOperationsMask === 16, 'what is dragged: ' + JSON.stringify(data));
    mouse('mouseMoved', 740);
    assert(c.value('told.join()') === '', 'the mouse carries nothing');
    drag('dragEnter', data);
    drag('dragOver', data);
    assert(c.value('told.join()') === 'enter', 'over the target: ' + c.value('told.join()'));
    drag('drop', data);
    mouse('mouseReleased', 740);
    assert(c.value('told.join()') === 'enter,drop cargo,end', 'dropped: ' + c.value('told.join()'));

    // Data of the client's own, and a drag the engine carries as a hand's.
    c.value('told.length = 0');
    const own = { items: [{ mimeType: 'text/plain', data: 'ours' }], files: [], dragOperationsMask: 1 };
    for (const type of ['dragEnter', 'dragOver', 'drop']) drag(type, own);
    assert(c.value('told.join()') === 'enter,drop ours', 'from outside: ' + c.value('told.join()'));
    c.call('Input.setInterceptDrags', { enabled: false });
    c.value('told.length = 0');
    mouse('mouseMoved', 540);
    mouse('mousePressed', 540);
    for (const x of [560, 700, 740]) mouse('mouseMoved', x);
    mouse('mouseReleased', 740);
    assert(c.value('told.join()') === 'enter,drop cargo,end', 'by the mouse alone: ' + c.value('told.join()'));
}

c.ws.close();
served.stop();
console.log('PASS test_cdp_history');
