// The Audio settings panel (system/settings/audio.html): the shell (tabs,
// footer, the meter tick, sizing, what the app allows) and the Volume tab.
// The other tabs are their own files (audio-eq-tab.js, audio-dynamics.js,
// audio-hearing.js, audio-output-tab.js), each adding itself through
// window.AudioPanel; audio.html calls AudioPanel.start() once all are in.
// A part the app has turned off (bro.audio.output.policy) shows as off here.
(function() {
    var UI = PanelUI, el = UI.el;
    var out = bro.audio && bro.audio.output;
    var panel = document.getElementById('panel');
    var tabsEl = document.getElementById('tabs');
    var pagesEl = document.getElementById('pages');
    var footer = document.getElementById('footer');
    var tabs = [], current = null, groups = [], meterFns = [];

    var GROUPS = [['music', 'Music'], ['effects', 'Effects'], ['voice', 'Voice'], ['ambience', 'Ambience'], ['interface', 'Interface']];

    function policy() {
        try { return out ? out.policy() : null; } catch (e) { return null; }
    }

    var AP = {
        UI: UI, el: el, out: out, GROUPS: GROUPS,

        // A tab. opts: what (the name a reset asks about), resets() (the
        // prefixes it resets). The tab may set show, hide, tick(meters) and
        // resize(width, height).
        addTab: function(id, label, opts) {
            var t = { id: id, label: label, what: (opts && opts.what) || label.toLowerCase(),
                      resets: (opts && opts.resets) || function() { return []; } };
            t.tab = el('span', 'tab', tabsEl, label);
            t.tab.id = 'tab-' + id;
            t.page = el('div', 'page', pagesEl);
            t.tab.addEventListener('click', function() { AP.showTab(t); });
            tabs.push(t);
            return t;
        },

        // A group (PanelUI.group); `part` (a name, or a function giving one)
        // is the policy part that turns it off in this app.
        group: function(parent, opts) {
            var part = opts.part;
            if (typeof part === 'function') opts.part = 'dynamic';
            var g = UI.group(parent, opts);
            if (part) groups.push({ g: g, part: part });
            return g;
        },

        refreshPolicy: function() {
            var p = policy();
            for (var i = 0; i < groups.length; i++) {
                var part = typeof groups[i].part === 'function' ? groups[i].part() : groups[i].part;
                var off = !!(p && part && p[part] === false);
                groups[i].g.note.style.setProperty('display', off ? 'block' : 'none');
                groups[i].g.refresh();
            }
        },

        showTab: function(t) {
            if (typeof t === 'string') t = tabs.filter(function(x) { return x.id === t; })[0];
            if (!t) return;
            if (current && current !== t && current.hide) current.hide();
            current = t;
            for (var i = 0; i < tabs.length; i++) {
                tabs[i].tab.className = 'tab' + (tabs[i] === t ? ' on' : '');
                tabs[i].page.className = 'page' + (tabs[i] === t ? ' on' : '');
            }
            if (t.show) t.show();
            AP.refreshPolicy();
            layout();
        },

        current: function() { return current; },
        // Called with the meters on every tick while the panel shows.
        onMeters: function(fn) { meterFns.push(fn); },
        // The width a page's contents have.
        width: function() { return PanelLayout.content().width - 48 - 10; },

        start: function() {
            footerBar();
            PanelLayout.onResize(layout);
            if (!out) {
                el('div', 'note warn', pagesEl, 'Audio output is not available in this build.');
                return;
            }
            AP.showTab(tabs[0]);
        }
    };
    window.AudioPanel = AP;

    function layout() {
        PanelLayout.positionContent(panel);
        var c = PanelLayout.content();
        var h = c.height - 14 - 44 - 50 - 8;
        for (var i = 0; i < tabs.length; i++) tabs[i].page.style.setProperty('height', h + 'px');
        if (current && current.resize) current.resize(AP.width(), h);
    }

    // ── Volume ────────────────────────────────────────────────────────────
    var vol = AP.addTab('volume', 'Volume', {
        what: 'volumes', resets: function() {
            return ['audio.masterVolume', 'audio.muted'].concat(GROUPS.map(function(g) { return 'audio.' + g[0] + '.volume'; }),
                                                                 GROUPS.map(function(g) { return 'audio.' + g[0] + '.muted'; }));
        }
    });
    (function() {
        var sliders = [], meters = {}, outMeter, solos = [];
        var m = UI.group(vol.page, { title: 'Master' });
        var master = UI.slider(m.body, { label: 'Volume', key: 'audio.masterVolume', min: 0, max: 1, step: 0.01, fmt: UI.pctText, valueWidth: 52 });
        sliders.push(master);
        outMeter = UI.stereoMeter(master.row, 96);
        UI.spacer(master.row, 10);
        UI.tag(master.row, { label: 'Mute', key: 'audio.muted', cls: 'mute' });

        var g = AP.group(vol.page, { title: 'Sound groups', part: 'groups',
                                     hint: 'Apps tag what they play; untagged sound counts as effects. Solo plays one group alone while this panel is open.' });
        GROUPS.forEach(function(gr) {
            var s = UI.slider(g.body, { label: gr[1], key: 'audio.' + gr[0] + '.volume', min: 0, max: 2, step: 0.01,
                                        snap: 1, snapBy: 0.03, fmt: UI.pctText, valueWidth: 52 });
            sliders.push(s);
            meters[gr[0]] = UI.meter(s.row, 96);
            UI.spacer(s.row, 10);
            UI.tag(s.row, { label: 'M', key: 'audio.' + gr[0] + '.muted', cls: 'mute', title: 'Mute' });
            solos.push(UI.tag(s.row, {
                label: 'S', cls: 'solo', title: 'Hear this group alone',
                get: function() { return out && out.soloed() === gr[0]; },
                set: function(v) { if (out) out.solo(v ? gr[0] : null); },
                onChange: function() { solos.forEach(function(x) { x.refresh(); }); }
            }));
            var eqTag = UI.tag(s.row, {
                label: 'EQ', title: 'This group\'s equalizer',
                get: function() { return UI.getJson('audio.' + gr[0] + '.eq.bands', []).length > 0 && UI.get('audio.' + gr[0] + '.eq.on') === true; },
                onClick: function() { AP.selectCurve(gr[0]); AP.showTab('eq'); }
            });
            eqTag.el.id = 'eq-' + gr[0];
        });

        vol.show = function() { if (out) out.watchGroups(true); };
        vol.hide = function() { if (out) out.watchGroups(false); };
        vol.resize = function(w) {
            var sw = Math.max(140, Math.min(360, w - 28 - 120 - 62 - 96 - 10 - 110));
            sliders.forEach(function(s) { s.input.style.setProperty('width', sw + 'px'); });
        };
        vol.tick = function(mt) {
            outMeter.set(UI.meterPos(mt.out.peak[0]), UI.meterPos(mt.out.peak[1]));
            GROUPS.forEach(function(gr) { meters[gr[0]].set(UI.meterPos(mt.groups[gr[0]])); });
        };
        AP.clearSolo = function() {
            if (out && out.soloed()) { out.solo(null); solos.forEach(function(x) { x.refresh(); }); }
        };
    })();

    // ── Footer: bypass, the delay added, the resets ───────────────────────
    function footerBar() {
        var bypass = UI.toggle(footer, { label: 'Bypass', key: 'audio.bypass',
                                         title: 'Compare: every equalizer and effect set aside while on' });
        bypass.el.id = 'bypass';
        var lat = el('span', null, footer);
        lat.id = 'latency';
        var right = el('span', 'right', footer);
        UI.resetButton(right, footer, {
            label: 'Reset tab…',
            what: function() { return current ? 'the ' + current.what : 'this tab'; },
            prefixes: function() { return current ? current.resets() : []; },
            after: function() { AP.refreshPolicy(); }
        }).id = 'reset-tab';
        UI.resetButton(right, footer, {
            label: 'Reset all audio…', what: function() { return 'every audio setting'; },
            prefixes: function() { return ['audio']; }
        }).id = 'reset-all';

        var lastLat = '';
        setInterval(function() {
            if (!__bro.settingsUI.isVisible() || !current || !out) return;
            var t = '';
            try {
                var l = out.latency();
                t = l.lookaheadMs > 0 ? 'adds ' + l.lookaheadMs.toFixed(0) + ' ms' : 'adds no delay';
            } catch (e) {}
            if (t !== lastLat) { lat.textContent = t; lastLat = t; }
            var m = out.meters();
            for (var i = 0; i < meterFns.length; i++) meterFns[i](m);
            if (current.tick && (m.active || current.tickIdle)) current.tick(m);
        }, 50);
    }

    // A panel shown again finds the settings as they are now; closed, it
    // stops watching and lets go of any solo or test tone.
    var wasVisible = false;
    setInterval(function() {
        var v = __bro.settingsUI.isVisible();
        if (v && !wasVisible) { UI.refreshAll(); AP.refreshPolicy(); if (current && current.show) current.show(); layout(); }
        if (!v && wasVisible && out) {
            UI.flush();
            out.watchGroups(false);
            AP.clearSolo();
            if (current && current.hide) current.hide();
        }
        wasVisible = v;
    }, 250);
})();
