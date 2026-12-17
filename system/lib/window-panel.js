// The Window settings panel (system/settings/window.html): whether each app's
// window opens where it was when it last closed, and whether it stays above
// other windows (engine/window_placement.h).
(function() {
    var UI = PanelUI, el = UI.el;
    var WP = PanelTabs.create({
        resetAll: { label: 'Reset all window…', what: 'every window setting', prefixes: ['window'], id: 'reset-window' }
    });
    window.WindowPanel = WP;

    var tab = WP.addTab('window', 'Window', { what: 'window settings', resets: function() { return ['window.remember', 'window.onTop']; } });
    var kept;
    (function() {
        var g = WP.group(tab.page, { title: 'Where it opens',
            hint: 'Each app\u2019s window opens where it was when it last closed, the same size and maximized if it was, when a screen still shows that place.' });
        UI.toggle(WP.row(g.body, 'Remember'), { key: 'window.remember', label: 'Open where it was' }).el.id = 'window-remember';
        kept = el('div', 'kept', g.body);
        kept.id = 'window-kept';
        UI.button(g.body, 'Forget where this app was', function() {
            bro.settings.reset('window.placement', { scope: 'app' });
            draw();
        }).id = 'window-forget';

        var t = WP.group(tab.page, { title: 'Above other windows' });
        UI.seg(WP.row(t.body, 'Keep on top'), { key: 'window.onTop',
            options: [['app', 'As the app asks'], ['always', 'Always'], ['never', 'Never']] }).el.id = 'window-ontop';
    })();

    function draw() {
        var p = String(bro.settings.get('window.placement') || '').split(',').map(Number);
        if (p.length === 5 && p[2] > 0)
            kept.textContent = 'Kept for this app: ' + p[2] + ' \u00d7 ' + p[3] + ' at ' + p[0] + ', ' + p[1] + (p[4] ? ', maximized' : '');
        else kept.textContent = 'Nothing kept for this app yet: it is kept when the app closes.';
    }
    UI.onRefresh(draw);
    tab.show = draw;
})();
