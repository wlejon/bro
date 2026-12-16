// The Video settings panel (system/settings/video.html): the shell (tabs,
// footer, the tick, sizing, what the app allows) and the Display tab. The
// other tabs are their own files (video-quality.js, video-picture.js,
// video-comfort.js, video-perf.js), each adding itself through
// window.VideoPanel; video.html calls VideoPanel.start() once all are in.
// A part the app has turned off (bro.video.output.policy) shows as off here.
(function() {
    var UI = PanelUI, el = UI.el;
    var out = bro.video && bro.video.output;
    var panel = document.getElementById('panel');
    var tabsEl = document.getElementById('tabs');
    var pagesEl = document.getElementById('pages');
    var footer = document.getElementById('footer');
    var tabs = [], current = null, groups = [];
    var OFF_NOTE = 'Off in this app: it keeps its own look here. Your setting returns in other apps.';

    function policy() {
        try { return out ? out.policy() : null; } catch (e) { return null; }
    }

    var VP = {
        UI: UI, el: el, out: out,

        // A tab. opts: what (the name a reset asks about), resets() (the
        // prefixes it resets). The tab may set show, hide, tick() and
        // resize(width, height).
        addTab: function(id, label, opts) {
            var t = { id: id, label: label, what: (opts && opts.what) || label.toLowerCase(),
                      resets: (opts && opts.resets) || function() { return []; } };
            t.tab = el('span', 'tab', tabsEl, label);
            t.tab.id = 'tab-' + id;
            t.page = el('div', 'page', pagesEl);
            t.tab.addEventListener('click', function() { VP.showTab(t); });
            tabs.push(t);
            return t;
        },

        // A group (PanelUI.group); `part` is the policy part that turns it
        // off in this app.
        group: function(parent, opts) {
            if (opts.part) opts.offNote = OFF_NOTE;
            var g = UI.group(parent, opts);
            if (opts.part) groups.push({ g: g, part: opts.part });
            return g;
        },

        // A labelled row: the label, then whatever the caller puts in it.
        row: function(parent, label, hint) {
            var r = el('div', 'row', parent);
            var l = el('span', 'label', r, label);
            if (hint) l.title = hint;
            return r;
        },

        info: function() {
            try { return out ? out.info() : {}; } catch (e) { return {}; }
        },

        refreshPolicy: function() {
            var p = policy();
            for (var i = 0; i < groups.length; i++) {
                var off = !!(p && p[groups[i].part] === false);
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
            VP.refreshPolicy();
            layout();
        },

        current: function() { return current; },
        width: function() { return PanelLayout.content().inner - 10; },

        start: function() {
            footerBar();
            PanelLayout.onResize(layout);
            VP.showTab(tabs[0]);
        }
    };
    window.VideoPanel = VP;

    function layout() {
        PanelLayout.positionContent(panel);
        var c = PanelLayout.content();
        var h = c.height - 14 - 44 - 50 - 8;
        for (var i = 0; i < tabs.length; i++) tabs[i].page.style.setProperty('height', h + 'px');
        if (current && current.resize) current.resize(VP.width(), h);
    }

    // ── Display ───────────────────────────────────────────────────────────
    var disp = VP.addTab('display', 'Display', {
        what: 'display settings', resets: function() {
            return ['graphics.width', 'graphics.height', 'graphics.fullscreen', 'graphics.resizable',
                    'graphics.vsync', 'graphics.maxFps', 'graphics.backgroundFps'];
        }
    });
    (function() {
        // Common 16:9 and 16:10 sizes the display supports, plus the app's
        // bro.json default (so a reset round-trips). Any other size is the
        // window dragged to it, shown as "current".
        var CURATED = [[1280, 720], [1600, 900], [1920, 1080], [2560, 1440], [3840, 2160],
                       [1440, 900], [1680, 1050], [1920, 1200], [2560, 1600], [3440, 1440]];
        var modes = [];
        try { modes = bro.settings.getDisplayModes() || []; } catch (e) {}
        var supported = {}, maxRate = 0;
        modes.forEach(function(m) {
            supported[m.width + 'x' + m.height] = true;
            if (m.refreshRate > maxRate) maxRate = m.refreshRate;
        });
        var defaults = bro.settings.getDefaults('graphics');
        var defaultKey = defaults.width + 'x' + defaults.height;
        var keys = [defaultKey];
        CURATED.forEach(function(c) {
            var k = c[0] + 'x' + c[1];
            if ((supported[k] || !modes.length) && keys.indexOf(k) < 0) keys.push(k);
        });
        keys.sort(function(a, b) { var pa = a.split('x'), pb = b.split('x'); return pa[0] * pa[1] - pb[0] * pb[1]; });

        var win = UI.group(disp.page, { title: 'Window' });
        var r1 = VP.row(win.body, 'Size');
        var resSel = el('select', null, r1);
        resSel.id = 'size';
        resSel.style.setProperty('width', '220px');
        UI.spacer(r1, 12);
        var wIn = el('input', null, r1), hIn;
        wIn.type = 'text';
        wIn.id = 'size-w';
        UI.css(wIn, { width: '58px' });
        el('span', 'muted', r1, ' × ');
        hIn = el('input', null, r1);
        hIn.type = 'text';
        hIn.id = 'size-h';
        UI.css(hIn, { width: '58px' });
        UI.spacer(r1, 6);
        UI.button(r1, 'Apply', function() {
            var w = parseInt(wIn.value, 10), h = parseInt(hIn.value, 10);
            if (w >= 320 && h >= 200 && w <= 16384 && h <= 16384) {
                bro.settings.set('graphics.width', w);
                bro.settings.set('graphics.height', h);
            }
            UI.refreshAll();
        }, 'small').id = 'size-apply';
        function fillSizes() {
            var cur = bro.settings.get('graphics.width') + 'x' + bro.settings.get('graphics.height');
            resSel.innerHTML = '';
            var list = keys.indexOf(cur) < 0 ? [cur].concat(keys) : keys;
            list.forEach(function(k) {
                var o = el('option', null, resSel, k.replace('x', ' × ') + (k === defaultKey ? '  (app default)' : (keys.indexOf(k) < 0 ? '  (current)' : '')));
                o.value = k;
            });
            resSel.value = cur;
            wIn.value = String(bro.settings.get('graphics.width'));
            hIn.value = String(bro.settings.get('graphics.height'));
        }
        UI.onRefresh(fillSizes);
        resSel.addEventListener('change', function() {
            var p = resSel.value.split('x');
            bro.settings.set('graphics.width', parseInt(p[0], 10));
            bro.settings.set('graphics.height', parseInt(p[1], 10));
            fillSizes();
        });
        var r2 = VP.row(win.body, 'Mode');
        UI.seg(r2, { options: [[false, 'Windowed'], [true, 'Fullscreen']],
                     get: function() { return bro.settings.get('graphics.fullscreen') === true; },
                     set: function(v) { bro.settings.set('graphics.fullscreen', v === true || v === 'true'); } }).el.id = 'mode';
        var r3 = VP.row(win.body, '');
        UI.toggle(r3, { label: 'Resizable', key: 'graphics.resizable' });

        var frames = UI.group(disp.page, { title: 'Frame rate',
            hint: 'VSync waits for the display, so frames never tear. A cap holds the rate below what the display can show; frames you never see cost power and heat.' });
        var r4 = VP.row(frames.body, 'VSync');
        UI.toggle(r4, { label: '', key: 'graphics.vsync' }).el.id = 'vsync';
        var r5 = VP.row(frames.body, 'Cap');
        var CAPS = [[0, 'Off'], [30, '30'], [60, '60'], [90, '90'], [120, '120'], [144, '144'], [165, '165'], [240, '240'], [360, '360']];
        UI.seg(r5, { options: CAPS,
                     get: function() {
                         var m = Number(bro.settings.get('graphics.maxFps')) || 0, best = -1;
                         CAPS.forEach(function(c) { if (Math.abs(c[0] - m) < 0.5) best = c[0]; });
                         return best;
                     },
                     set: function(v) { UI.set('graphics.maxFps', Number(v), true); UI.refreshAll(); } }).el.id = 'cap';
        var capSlider = UI.slider(frames.body, { label: 'Exactly', key: 'graphics.maxFps', min: 0, max: 500, step: 1,
                                                 fmt: function(v) { return v > 0 ? Math.round(v) + ' fps' : 'no cap'; } });
        var r6 = VP.row(frames.body, 'In the background', 'While no window of this app has focus');
        var BG = [[0, 'Same'], [60, '60'], [30, '30'], [15, '15'], [5, '5']];
        UI.seg(r6, { key: 'graphics.backgroundFps', options: BG }).el.id = 'background-fps';

        var dev = UI.group(disp.page, { title: 'This display' });
        var rr = VP.row(dev.body, 'Refresh');
        var rateText = el('span', 'readout', rr, '');
        var rg = VP.row(dev.body, 'GPU');
        var gpuText = el('span', 'readout', rg, '');
        disp.show = function() {
            rateText.textContent = maxRate > 0 ? 'up to ' + Math.round(maxRate) + ' Hz' : 'unknown';
            var inf = VP.info();
            var parts = [];
            if (inf.gpu === false) parts.push('none (drawn on the CPU)');
            else {
                parts.push(inf.rayTracing ? 'ray tracing' : 'no ray tracing');
                parts.push(inf.hdr ? 'HDR output' : 'SDR output');
            }
            gpuText.textContent = parts.join(' · ');
        };
        disp.resize = function(w) { capSlider.input.style.setProperty('width', Math.max(160, Math.min(360, w - 30 - 120 - 84)) + 'px'); };
    })();

    // ── Footer: the resets ────────────────────────────────────────────────
    function footerBar() {
        var right = el('span', 'right', footer);
        UI.resetButton(right, footer, {
            label: 'Reset tab…',
            what: function() { return current ? 'the ' + current.what : 'this tab'; },
            prefixes: function() { return current ? current.resets() : []; },
            after: function() { VP.refreshPolicy(); }
        }).id = 'reset-tab';
        UI.resetButton(right, footer, {
            label: 'Reset all video…', what: function() { return 'every video setting'; },
            prefixes: function() { return ['graphics']; }
        }).id = 'reset-video';
        setInterval(function() {
            if (!__bro.settingsUI.isVisible() || !current) return;
            if (current.tick) current.tick();
        }, 100);
    }

    // A panel shown again finds the settings as they are now (a window
    // drag, F11, an app's allow).
    var wasVisible = false;
    setInterval(function() {
        var v = __bro.settingsUI.isVisible();
        if (v && !wasVisible) { UI.refreshAll(); VP.refreshPolicy(); if (current && current.show) current.show(); layout(); }
        if (!v && wasVisible) { UI.flush(); if (current && current.hide) current.hide(); }
        wasVisible = v;
    }, 250);
})();
