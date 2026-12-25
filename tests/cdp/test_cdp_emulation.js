// The language a client gives the pages, and the lines of grids and flex
// containers drawn over them.

const { launch, page, until, fixture } = require('./cdp_client.js');

const served = launch(fixture);
const c = page(served);

// ── the language ───────────────────────────────────────────────────────────
{
    const now = () => c.value('navigator.language + "|" + (1234.5).toLocaleString()');
    const before = now();
    c.value('window.told = 0, addEventListener("languagechange", () => told++), 0');
    c.call('Emulation.setLocaleOverride', { locale: 'de_DE' });
    assert(now() === 'de-DE|1.234,5', 'German: ' + now());
    until(() => c.value('told') > 0 || before.startsWith('de-DE'), 'the page is told');
    assert(c.ask('Emulation.setLocaleOverride', { locale: '!' }).error, 'no such language');
    c.call('Emulation.setLocaleOverride', {});
    assert(now() === before, 'its own again: ' + now());
    assert(c.ask('Emulation.setTimezoneOverride', { timezoneId: 'Asia/Tokyo' }).error, 'the time zone stays');
}

// ── grid and flex ──────────────────────────────────────────────────────────
{
    c.value(`(() => { const d = document.createElement('div');
        d.innerHTML = '<div id="g" style="display:grid;grid-template-columns:60px 80px;gap:10px;width:200px"><i>a</i><i>b</i><i>c</i></div>' +
                      '<div id="f" style="display:flex;gap:10px"><i>a</i><i>b</i></div>';
        document.body.prepend(d); return d.offsetHeight; })()`);
    const { root } = c.call('DOM.getDocument');
    const find = (selector) => c.call('DOM.querySelector', { nodeId: root.nodeId, selector }).nodeId;
    const picture = () => c.call('Page.captureScreenshot', { format: 'png' }).data;
    // One picture and the next alike: nothing is still changing.
    let bare = '';
    until(() => { const last = bare; bare = picture(); return bare === last; }, 'the page to be still');

    c.call('Overlay.enable');
    const seen = new Set([bare]);
    for (const [method, list, selector] of [['Overlay.setShowGridOverlays', 'gridNodeHighlightConfigs', '#g'],
                                            ['Overlay.setShowFlexOverlays', 'flexNodeHighlightConfigs', '#f']]) {
        c.call(method, { [list]: [{ nodeId: find(selector) }] });
        let shown = '';
        until(() => !seen.has(shown = picture()), selector + ' drawn over');
        seen.add(shown);
        c.call(method, { [list]: [] });
        until(() => picture() === bare, selector + ' taken off');
    }
    assert(c.ask('Overlay.setShowGridOverlays', { gridNodeHighlightConfigs: [{ nodeId: 999999 }] }).error, 'no such node');
}

c.ws.close();
served.stop();
console.log('PASS test_cdp_emulation');
