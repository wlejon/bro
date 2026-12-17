// The Notifications settings panel (system/settings/notifications.html):
// what apps may do to get attention (notifications, their sound, flashing
// the taskbar, beeps), quiet for a while, and the app in the background:
// its sound's volume and whether it stops (engine/viewer_style.h attention.*).
(function() {
    var UI = PanelUI, el = UI.el;
    var NP = PanelTabs.create({
        resetAll: { label: 'Reset all notifications…', what: 'every notification setting', prefixes: ['attention'], id: 'reset-attention' }
    });
    window.NotificationsPanel = NP;
    var sliders = [];
    function now() { return Date.now(); }
    function quietUntil() { return Number(bro.settings.get('attention.quietUntil')) || 0; }
    function quiet() {
        var q = bro.settings.get('attention.quiet');
        if (!(q === true || q === 'true')) return false;
        var u = quietUntil();
        return u <= 0 || now() < u;
    }
    function clock(ms) {
        var d = new Date(ms);
        var m = d.getMinutes();
        return d.getHours() + ':' + (m < 10 ? '0' : '') + m;
    }
    function setQuiet(on, minutes) {
        UI.write('attention.quiet', on);
        UI.write('attention.quietUntil', on && minutes ? now() + minutes * 60000 : 0);
        UI.refreshAll();
    }

    // ── Notifications ─────────────────────────────────────────────────────
    var nt = NP.addTab('notifications', 'Notifications', {
        what: 'notification settings',
        resets: function() { return ['attention.notifications', 'attention.flash', 'attention.quiet', 'attention.quietUntil']; }
    });
    (function() {
        var q = NP.group(nt.page, { title: 'Quiet',
            hint: 'No notifications, flashing or beeps from any app while it lasts.' });
        var qr = NP.row(q.body, '');
        [[60, 'For an hour'], [180, 'For 3 hours'], [0, 'Until I turn it off']].forEach(function(p) {
            var b = UI.button(qr, p[1], function() { setQuiet(true, p[0]); }, 'small');
            b.setAttribute('data-quiet', String(p[0]));
            UI.spacer(qr, 6);
        });
        UI.button(qr, 'Off', function() { setQuiet(false, 0); }, 'small ghost').id = 'quiet-off';
        var state = el('span', 'state', qr);
        state.id = 'quiet-state';
        UI.onRefresh(function() {
            var u = quietUntil();
            state.textContent = !quiet() ? 'Not quiet' : u > 0 ? 'Quiet until ' + clock(u) : 'Quiet until you turn it off';
        });

        var n = NP.group(nt.page, { title: 'From apps',
            hint: 'The notifications apps send to the desktop, and their sound.' });
        UI.seg(NP.row(n.body, 'Notifications'), { key: 'attention.notifications',
            options: [['all', 'Shown, with sound'], ['silent', 'Shown silently'], ['off', 'Not shown']] }).el.id = 'notifications';
        UI.seg(NP.row(n.body, 'Flashing'), { key: 'attention.flash',
            options: [['allow', 'Apps may flash the taskbar'], ['never', 'Never']] }).el.id = 'attention-flash';
        UI.css(el('div', 'group-hint', n.body, 'Beeps sound only with notifications shown with sound.'), { margin: '4px 0 0 0' });
    })();

    // ── In the background ─────────────────────────────────────────────────
    var bg = NP.addTab('background', 'In the background', {
        what: 'background settings', resets: function() { return ['attention.backgroundVolume', 'attention.pauseInBackground']; }
    });
    (function() {
        var g = NP.group(bg.page, { title: 'When another window has focus',
            hint: 'The app as you work in something else. The frame rate it is held to is in Video, Display.' });
        var vol = UI.slider(g.body, { label: 'Volume', key: 'attention.backgroundVolume', min: 0, max: 1, step: 0.01,
            fmt: function(v) { return v < 0.005 ? 'muted' : v > 0.995 ? 'as in front' : Math.round(v * 100) + '%'; } });
        vol.input.id = 'background-volume';
        sliders.push(vol);
        var pr = NP.row(g.body, 'Pause');
        UI.toggle(pr, { key: 'attention.pauseInBackground', label: 'Stop its time and sound until you come back' }).el.id = 'pause-in-background';
        UI.css(el('div', 'group-hint', g.body, 'An app that keeps its own pace (a call, a recording) runs on.'), { margin: '4px 0 0 0' });
    })();

    NP.resize = function(w) {
        var sw = Math.max(160, Math.min(380, w - 30 - 120 - 130));
        sliders.forEach(function(s) { s.input.style.setProperty('width', sw + 'px'); s.value.style.setProperty('width', '110px'); });
    };
    nt.resize = bg.resize = NP.resize;
})();
