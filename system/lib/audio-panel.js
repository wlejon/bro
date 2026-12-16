// The Audio settings panel (system/settings/audio.html): six tabs over the
// `audio.*` keys (docs/settings.md "Audio output"). Volume (master, groups
// with activity meters), Equalizer (the tone curve and each group's, on a
// graph over the live spectrum), Headphones (correction, crossfeed, width),
// Dynamics (night mode, leveller), Hearing (per-ear compensation, mono,
// balance), Output (limiter, gain, what this app allows). A part the app has
// turned off (bro.audio.output.policy) shows as off in this app.
(function() {
    var UI = AudioUI, el = UI.el;
    var out = bro.audio && bro.audio.output;
    var panel = document.getElementById('panel');
    PanelLayout.onResize(function() { PanelLayout.positionContent(panel); });

    var GROUPS = [['music', 'Music'], ['effects', 'Effects'], ['voice', 'Voice'], ['ambience', 'Ambience'], ['interface', 'Interface']];
    var HEAR_HZ = ['250', '500', '1k', '2k', '4k', '8k'];
    var tabsEl = document.getElementById('tabs');
    var pagesEl = document.getElementById('pages');
    var footer = document.getElementById('footer');
    var tabs = [];
    var current = null;
    var sections = [];

    function policy() {
        try { return out ? out.policy() : null; } catch (e) { return null; }
    }

    function addTab(id, label, resetPrefixes) {
        var t = { id: id, label: label, resets: resetPrefixes, tick: null, show: null, hide: null };
        t.tab = el('span', 'atab', tabsEl, label);
        t.page = el('div', 'page', pagesEl);
        t.tab.addEventListener('click', function() { showTab(t); });
        tabs.push(t);
        return t;
    }

    function showTab(t) {
        if (current && current.hide) current.hide();
        current = t;
        for (var i = 0; i < tabs.length; i++) {
            tabs[i].tab.className = 'atab' + (tabs[i] === t ? ' on' : '');
            tabs[i].page.className = 'page' + (tabs[i] === t ? ' on' : '');
        }
        if (t.show) t.show();
        refreshPolicy();
    }

    // A titled block; `part` names the policy part that turns it off.
    function section(parent, title, part, hint) {
        var s = el('div', 'section', parent);
        if (title) el('h2', null, s, title);
        if (part) UI.policyNote(s, part);
        if (hint) el('div', 'hint', s, hint);
        var body = el('div', 'body', s);
        if (part) sections.push({ el: s, part: part });
        return body;
    }

    function refreshPolicy() {
        var p = policy();
        for (var i = 0; i < sections.length; i++) {
            var s = sections[i];
            var part = typeof s.part === 'function' ? s.part() : s.part;
            var off = !!(p && part && p[part] === false);
            s.el.className = 'section' + (off ? ' blocked' : '');
        }
    }

    // ── Volume ────────────────────────────────────────────────────────────
    var vol = addTab('volume', 'Volume', ['audio.masterVolume', 'audio.muted', 'audio.music', 'audio.effects',
                                          'audio.voice', 'audio.ambience', 'audio.interface']);
    var groupMeters = {};
    var outMeters = [];
    (function() {
        var b = section(vol.page, 'Master');
        var master = UI.slider(b, { label: 'Volume', key: 'audio.masterVolume', min: 0, max: 1, step: 0.01, width: 170, fmt: UI.pctText });
        master.row.lastChild.style.setProperty('width', '46px');
        var mbox = el('span', 'stereo', master.row);
        outMeters.push(UI.meter(mbox, 80));
        el('br', null, mbox);
        outMeters.push(UI.meter(mbox, 80));
        var gap = el('span', null, master.row); gap.style.setProperty('display', 'inline-block'); gap.style.setProperty('width', '8px');
        UI.toggle(master.row, { label: 'Mute', key: 'audio.muted', small: true, cls: 'mute' });

        var g = section(vol.page, 'Groups', 'groups', 'Apps tag what they play; untagged sound counts as effects.');
        GROUPS.forEach(function(gr) {
            var s = UI.slider(g, { label: gr[1], key: 'audio.' + gr[0] + '.volume', min: 0, max: 1.5, step: 0.01,
                                   snap: 1, snapBy: 0.03, width: 170, fmt: UI.pctText });
            s.row.lastChild.style.setProperty('width', '46px');
            groupMeters[gr[0]] = UI.meter(s.row, 80);
            var sp = el('span', null, s.row); sp.style.setProperty('display', 'inline-block'); sp.style.setProperty('width', '8px');
            UI.toggle(s.row, { label: 'M', key: 'audio.' + gr[0] + '.muted', small: true, title: 'Mute', cls: 'mute' });
            var eqChip = UI.button(s.row, 'EQ', function() { selectCurve(gr[0]); showTab(eq); }, 'small');
            eqChip.className = 'achip small';
            UI.onRefresh(function() {
                var bands = UI.getJson('audio.' + gr[0] + '.eq.bands', []);
                eqChip.className = 'achip small' + (bands.length && UI.get('audio.' + gr[0] + '.eq.on') ? ' on' : '');
            });
        });
        vol.show = function() { if (out) out.watchGroups(true); };
        vol.hide = function() { if (out) out.watchGroups(false); };
        vol.tick = function(m) {
            outMeters[0].set(UI.meterPos(m.out.peak[0]));
            outMeters[1].set(UI.meterPos(m.out.peak[1]));
            GROUPS.forEach(function(gr) { groupMeters[gr[0]].set(UI.meterPos(m.groups[gr[0]])); });
        };
    })();

    // ── Equalizer ─────────────────────────────────────────────────────────
    var eq = addTab('eq', 'Equalizer', null);
    var curvePrefix = 'audio.eq';
    var graph, curveChips = {}, curveOn, bandBox, bandHint, bandCtl = {};
    var PRESETS = [
        ['flat', 'Flat', []],
        ['bass', 'Bass boost', [{ type: 'lowshelf', freq: 105, gain: 6, q: 0.7 }]],
        ['treble', 'Treble boost', [{ type: 'highshelf', freq: 6000, gain: 5, q: 0.7 }]],
        ['warm', 'Warm', [{ type: 'lowshelf', freq: 200, gain: 3, q: 0.7 }, { type: 'highshelf', freq: 8000, gain: -3, q: 0.7 }]],
        ['bright', 'Bright', [{ type: 'highshelf', freq: 4000, gain: 4, q: 0.7 }]],
        ['loudness', 'Quiet listening', [{ type: 'lowshelf', freq: 100, gain: 6, q: 0.7 }, { type: 'highshelf', freq: 10000, gain: 4, q: 0.7 }]],
        ['vocal', 'Vocal clarity', [{ type: 'bell', freq: 250, gain: -2, q: 1 }, { type: 'bell', freq: 3000, gain: 3, q: 1 }]],
        ['harsh', 'Less harshness', [{ type: 'bell', freq: 3500, gain: -4, q: 1.4 }, { type: 'bell', freq: 7000, gain: -3, q: 2 }]],
        ['speech', 'Speech', [{ type: 'lowcut', freq: 100, slope: 24 }, { type: 'bell', freq: 3000, gain: 3, q: 1 }, { type: 'highshelf', freq: 10000, gain: -2, q: 0.7 }]],
        ['night', 'Less rumble', [{ type: 'lowcut', freq: 60, slope: 12 }, { type: 'lowshelf', freq: 120, gain: -4, q: 0.7 }]]
    ];

    function curveFromSettings() {
        return { on: UI.get(curvePrefix + '.on') === true,
                 preamp: Number(UI.get(curvePrefix + '.preamp')) || 0,
                 bands: UI.getJson(curvePrefix + '.bands', []) };
    }
    function writeBands(bands, now) { UI.set(curvePrefix + '.bands', bands, now); }

    function selectCurve(name) {
        curvePrefix = name === 'eq' ? 'audio.eq' : 'audio.' + name + '.eq';
        for (var k in curveChips) curveChips[k].className = 'achip' + (k === name ? ' on' : '');
        graph.selected = -1;
        graph.setCurve(curveFromSettings());
        if (curveOn) curveOn.refresh();
        showBand(-1);
        refreshPolicy();
    }

    function freqToUi(f) { return Math.log(f / 20) / Math.log(1000) * 1000; }
    function uiToFreq(u) { return Math.round(20 * Math.pow(1000, u / 1000)); }
    function qToUi(q) { return Math.log(q / 0.1) / Math.log(200) * 1000; }
    function uiToQ(u) { return Math.round(0.1 * Math.pow(200, u / 1000) * 100) / 100; }

    function editBand(fn, now) {
        var i = graph.selected;
        if (i < 0) return;
        fn(graph.curve.bands[i]);
        graph.recompute();
        writeBands(graph.curve.bands, now);
    }

    function showBand(i) {
        bandBox.style.setProperty('display', i >= 0 ? 'block' : 'none');
        bandHint.style.setProperty('display', i >= 0 ? 'none' : 'block');
        if (i < 0) return;
        var b = graph.curve.bands[i];
        var cut = b.type === 'lowcut' || b.type === 'highcut';
        var gainless = cut || b.type === 'notch' || b.type === 'bandpass';
        bandCtl.title.textContent = 'Band ' + (i + 1);
        bandCtl.type.value = b.type || 'bell';
        bandCtl.channel.value = b.channel || 'both';
        bandCtl.on.refresh();
        bandCtl.freq.setValue(b.freq || 1000);
        bandCtl.gain.setValue(b.gain || 0);
        bandCtl.gain.input.disabled = gainless;
        bandCtl.q.setValue(b.q || 0.707);
        bandCtl.q.row.style.setProperty('display', cut ? 'none' : 'inline-block');
        bandCtl.slope.style.setProperty('display', cut ? 'inline-block' : 'none');
        bandCtl.slope.value = String(b.slope || 12);
    }

    // A compact slider for the band editor (not bound to a key).
    function mini(parent, label, min, max, step, fmt, toUi, fromUi, onInput) {
        var wrap = el('span', null, parent);
        wrap.style.setProperty('display', 'inline-block');
        wrap.style.setProperty('margin-right', '10px');
        el('span', 'dim', wrap, label + ' ');
        var input = el('input', 'arange', wrap);
        input.type = 'range'; input.min = String(min); input.max = String(max); input.step = String(step);
        input.style.setProperty('width', '110px');
        var v = el('span', 'readout', wrap);
        v.style.setProperty('display', 'inline-block');
        v.style.setProperty('width', '58px');
        v.style.setProperty('text-align', 'right');
        function fire(now) { var x = fromUi(Number(input.value)); v.textContent = fmt(x); onInput(x, now); }
        input.addEventListener('input', function() { fire(false); });
        input.addEventListener('change', function() { fire(true); });
        return { row: wrap, input: input, setValue: function(x) { input.value = String(toUi(x)); v.textContent = fmt(x); } };
    }

    (function() {
        var top = el('div', 'arow', eq.page);
        [['eq', 'Tone']].concat(GROUPS).forEach(function(c) {
            curveChips[c[0]] = UI.button(top, c[1], function() { selectCurve(c[0]); });
            curveChips[c[0]].className = 'achip';
        });
        var s = section(eq.page, null, function() { return curvePrefix === 'audio.eq' ? 'eq' : 'groups'; });
        var canvas = el('canvas', null, s);
        graph = new EqGraph(canvas, {
            width: 500, height: 176, range: 18,
            onChange: function(curve, final) { writeBands(curve.bands, final); showBand(graph.selected); },
            onSelect: function(i) { showBand(i); }
        });

        var editor = el('div', null, s);
        editor.style.setProperty('height', '76px');
        editor.style.setProperty('padding-top', '4px');
        bandHint = el('div', 'hint', editor);
        bandHint.style.setProperty('margin', '8px 0 0 0');
        bandHint.style.setProperty('line-height', '18px');
        el('div', null, bandHint, 'Drag a node to move a band: across for frequency, up and down for gain.');
        el('div', null, bandHint, 'Click a node to edit it, double-click empty ground to add one.');
        el('div', null, bandHint, 'The wheel over a node changes its width (Q), or a cut\'s slope.');
        bandBox = el('div', null, editor);
        var r1 = el('div', 'arow', bandBox);
        bandCtl.title = el('span', 'readout', r1, 'Band');
        bandCtl.title.style.setProperty('display', 'inline-block');
        bandCtl.title.style.setProperty('width', '60px');
        bandCtl.type = UI.select(r1, { options: [['bell', 'Bell'], ['lowshelf', 'Low shelf'], ['highshelf', 'High shelf'],
                                                  ['lowcut', 'Low cut'], ['highcut', 'High cut'], ['notch', 'Notch'], ['bandpass', 'Band pass']],
                                       get: function() { var b = graph && graph.curve.bands[graph.selected]; return b ? b.type || 'bell' : 'bell'; },
                                       set: function(v) { editBand(function(b) { b.type = v; }, true); showBand(graph.selected); } }).el;
        bandCtl.channel = UI.select(r1, { options: [['both', 'Both ears'], ['left', 'Left'], ['right', 'Right'], ['mid', 'Mid'], ['side', 'Side']],
                                          get: function() { var b = graph && graph.curve.bands[graph.selected]; return b ? b.channel || 'both' : 'both'; },
                                          set: function(v) { editBand(function(b) { b.channel = v; }, true); } }).el;
        bandCtl.on = UI.toggle(r1, { label: 'On',
                                     get: function() { var b = graph && graph.curve.bands[graph.selected]; return !b || b.on !== false; },
                                     set: function(v) { editBand(function(b) { b.on = v; }, true); } });
        UI.button(r1, 'Remove', function() {
            var i = graph.selected;
            if (i < 0) return;
            graph.curve.bands.splice(i, 1);
            graph.selected = -1;
            graph.recompute();
            writeBands(graph.curve.bands, true);
            showBand(-1);
        }, 'danger');
        var r2 = el('div', 'arow', bandBox);
        bandCtl.freq = mini(r2, 'Freq', 0, 1000, 1, UI.hzText, freqToUi, uiToFreq,
                            function(v, now) { editBand(function(b) { b.freq = v; }, now); });
        bandCtl.gain = mini(r2, 'Gain', -18, 18, 0.1, function(v) { return UI.dbText(v); }, null, null,
                            function(v, now) { editBand(function(b) { b.gain = v; }, now); });
        bandCtl.gain.setValue = (function(input, wrap) {
            var span = wrap.lastChild;
            return function(x) { input.value = String(x); span.textContent = UI.dbText(x); };
        })(bandCtl.gain.input, bandCtl.gain.row);
        var r3 = el('div', 'arow', bandBox);
        bandCtl.q = mini(r3, 'Q   ', 0, 1000, 1, function(v) { return v.toFixed(2); }, qToUi, uiToQ,
                         function(v, now) { editBand(function(b) { b.q = v; }, now); });
        bandCtl.slope = UI.select(r3, { options: [[6, '6 dB/oct'], [12, '12 dB/oct'], [18, '18 dB/oct'], [24, '24 dB/oct'], [36, '36 dB/oct'], [48, '48 dB/oct']],
                                        get: function() { var b = graph && graph.curve.bands[graph.selected]; return b ? b.slope || 12 : 12; },
                                        set: function(v) { editBand(function(b) { b.slope = Number(v); }, true); } }).el;

        var bottom = el('div', 'arow', s);
        bottom.style.setProperty('margin-top', '4px');
        curveOn = UI.toggle(bottom, { label: 'On',
                                      get: function() { return UI.get(curvePrefix + '.on') === true; },
                                      set: function(v) { UI.set(curvePrefix + '.on', v, true); graph.setCurve(curveFromSettings()); } });
        var pre = mini(bottom, 'Preamp', -18, 6, 0.1, function(v) { return UI.dbText(v); }, function(v) { return v; }, function(v) { return v; },
                       function(v, now) { UI.set(curvePrefix + '.preamp', v, now); graph.curve.preamp = v; graph.recompute(); });
        UI.onRefresh(function() { pre.setValue(Number(UI.get(curvePrefix + '.preamp')) || 0); });
        UI.select(bottom, { options: [['', 'Presets…']].concat(PRESETS.map(function(p) { return [p[0], p[1]]; })),
                            width: 120, get: function() { return ''; },
                            set: function(v) {
                                var p = PRESETS.filter(function(x) { return x[0] === v; })[0];
                                if (!p) return;
                                var bands = p[2].map(function(b) { var c = {}; for (var k in b) c[k] = b[k]; return c; });
                                writeBands(bands, true);
                                UI.set(curvePrefix + '.on', true, true);
                                graph.selected = -1;
                                graph.setCurve(curveFromSettings());
                                curveOn.refresh();
                                showBand(-1);
                            } });
        UI.onRefresh(function() { if (graph) { graph.setCurve(curveFromSettings()); showBand(graph.selected); } });
        eq.show = function() { selectCurve(curvePrefix === 'audio.eq' ? 'eq' : curvePrefix.split('.')[1]); };
        eq.resetPrefix = function() { return [curvePrefix]; };
        eq.tick = function() {
            var spec = out ? out.spectrum('out', 120, 20, 20000) : null;
            if (spec) graph.setSpectrum(spec);
        };
    })();

    // ── Headphones ────────────────────────────────────────────────────────
    var hp = addTab('headphones', 'Headphones', ['audio.correction', 'audio.crossfeed', 'audio.stereo.width', 'audio.stereo.swap']);
    (function() {
        var c = section(hp.page, 'Correction', 'correction', 'Paste a parametric EQ for your headphones (AutoEq, Equalizer APO format).');
        var r = el('div', 'arow', c);
        UI.toggle(r, { label: 'On', key: 'audio.correction.on', onChange: function() { cgraph.setCurve(corr()); } });
        var name = el('span', 'readout', r);
        name.style.setProperty('margin-left', '6px');
        UI.onRefresh(function() {
            var n = UI.get('audio.correction.name');
            var bands = UI.getJson('audio.correction.bands', []);
            name.textContent = bands.length ? (n || 'Custom') + '  ·  ' + bands.length + ' filters, preamp ' + UI.dbText(Number(UI.get('audio.correction.preamp')) || 0)
                                            : 'None loaded';
        });
        var ccan = el('canvas', null, c);
        var cgraph = new EqGraph(ccan, { width: 500, height: 84, range: 12, editable: false });
        function corr() { return { on: UI.get('audio.correction.on') === true, preamp: Number(UI.get('audio.correction.preamp')) || 0,
                                   bands: UI.getJson('audio.correction.bands', []) }; }
        UI.onRefresh(function() { cgraph.setCurve(corr()); });
        var ta = el('textarea', null, c);
        ta.setAttribute('placeholder', 'Preamp: -6.2 dB\nFilter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70\n...');
        ta.style.setProperty('height', '50px');
        var r2 = el('div', 'arow', c);
        var status = el('span', 'dim');
        UI.button(r2, 'Load pasted', function() {
            try {
                var curve = out.parseCorrection(ta.value || '');
                var first = (ta.value.split('\n')[0] || '').replace(/^#\s*/, '').trim();
                UI.set('audio.correction.bands', curve.bands, true);
                UI.set('audio.correction.preamp', curve.preamp, true);
                UI.set('audio.correction.name', /^(preamp|filter)/i.test(first) ? 'Custom' : first.slice(0, 40), true);
                UI.set('audio.correction.on', true, true);
                status.textContent = 'Loaded ' + curve.bands.length + ' filters.';
                ta.value = '';
                UI.refreshAll();
            } catch (e) {
                status.textContent = String(e && e.message || e).replace(/^.*parseCorrection: /, '');
            }
        });
        UI.button(r2, 'Clear', function() {
            bro.settings.reset('audio.correction');
            status.textContent = '';
            UI.refreshAll();
        }, 'danger');
        r2.appendChild(status);

        var sp = section(hp.page, 'Space', 'spatial');
        var cf = UI.slider(sp, { label: 'Crossfeed', key: 'audio.crossfeed.amount', min: 0, max: 1, step: 0.01, fmt: UI.pctText });
        UI.toggle(cf.row, { label: 'On', key: 'audio.crossfeed.on' });
        el('span', 'dim', cf.row, 'speakers-like');
        var w = UI.slider(sp, { label: 'Width', key: 'audio.stereo.width', min: 0, max: 2, step: 0.01, snap: 1, snapBy: 0.04, fmt: UI.pctText });
        UI.toggle(w.row, { label: 'Swap L/R', key: 'audio.stereo.swap' });
    })();

    // ── Dynamics ──────────────────────────────────────────────────────────
    var dyn = addTab('dynamics', 'Dynamics', ['audio.night', 'audio.leveller']);
    var nightMeter, nightText, levMeter, levText;
    (function() {
        var n = section(dyn.page, 'Night mode', 'dynamics', 'Pulls loud moments down and lifts quiet ones: for late nights and noisy rooms.');
        var a = UI.slider(n, { label: 'Amount', key: 'audio.night.amount', min: 0, max: 1, step: 0.01, fmt: UI.pctText });
        UI.toggle(a.row, { label: 'On', key: 'audio.night.on' });
        var mr = el('div', 'arow', n);
        el('span', 'alabel', mr, 'Working');
        nightMeter = UI.meter(mr, 200, 'gr');
        nightText = el('span', 'avalue', mr, '');

        var l = section(dyn.page, 'Leveller', 'dynamics', 'Holds loudness steady across scenes and apps, changing slowly.');
        var t = UI.slider(l, { label: 'Target', key: 'audio.leveller.target', min: -36, max: -10, step: 0.5,
                               fmt: function(v) { return Math.round(v) + ' LUFS'; } });
        UI.toggle(t.row, { label: 'On', key: 'audio.leveller.on' });
        UI.slider(l, { label: 'Most boost', key: 'audio.leveller.maxBoost', min: 0, max: 24, step: 0.5, fmt: function(v) { return '+' + v.toFixed(1) + ' dB'; } });
        var lr = el('div', 'arow', l);
        el('span', 'alabel', lr, 'Gain now');
        levMeter = UI.meter(lr, 200);
        levText = el('span', 'avalue', lr, '');
        var ld = el('div', 'arow', l);
        el('span', 'alabel', ld, 'Loudness');
        var loud = el('span', 'readout', ld, '');
        dyn.tick = function(m) {
            nightMeter.set(Math.min(1, -m.night / 20));
            nightText.textContent = m.night < -0.05 ? UI.dbText(m.night) : '';
            levMeter.set((m.leveller + 12) / 24);
            levText.textContent = UI.dbText(m.leveller);
            loud.textContent = m.loudness > -69 ? m.loudness.toFixed(1) + ' LUFS' : 'silent';
        };
    })();

    // ── Hearing ───────────────────────────────────────────────────────────
    var hear = addTab('hearing', 'Hearing', ['audio.hearing', 'audio.stereo.mono', 'audio.stereo.balance']);
    (function() {
        var h = section(hear.page, 'Hearing compensation', 'hearing', 'Boost where you hear less, per ear, at the audiogram frequencies.');
        var r = el('div', 'arow', h);
        var linked = false;
        UI.toggle(r, { label: 'On', key: 'audio.hearing.on', onChange: function() { hgraph.recompute(); } });
        UI.toggle(r, { label: 'Same both ears', get: function() { return linked; }, set: function(v) { linked = v; } });
        var head = el('div', 'arow', h);
        el('span', 'alabel', head, '');
        HEAR_HZ.forEach(function(f) {
            var c = el('span', 'dim', head, f + ' Hz');
            c.style.setProperty('display', 'inline-block');
            c.style.setProperty('width', '66px');
            c.style.setProperty('text-align', 'center');
        });
        var inputs = { left: [], right: [] }, labels = { left: [], right: [] };
        ['left', 'right'].forEach(function(ear) {
            var row = el('div', 'arow', h);
            el('span', 'alabel', row, ear === 'left' ? 'Left ear' : 'Right ear');
            for (var i = 0; i < 6; i++) (function(i) {
                var cell = el('span', null, row);
                cell.style.setProperty('display', 'inline-block');
                cell.style.setProperty('width', '66px');
                var input = el('input', 'arange', cell);
                input.type = 'range'; input.min = '-12'; input.max = '24'; input.step = '0.5';
                input.style.setProperty('width', '60px');
                inputs[ear].push(input);
                function write(now) {
                    var v = Number(input.value);
                    var ears = linked ? ['left', 'right'] : [ear];
                    ears.forEach(function(e) {
                        var arr = UI.getJson('audio.hearing.' + e, [0, 0, 0, 0, 0, 0]).slice();
                        arr[i] = v;
                        inputs[e][i].value = String(v);
                        labels[e][i].textContent = (v > 0 ? '+' : '') + v;
                        UI.set('audio.hearing.' + e, arr, now);
                    });
                    hgraph.recompute();
                }
                input.addEventListener('input', function() { write(false); });
                input.addEventListener('change', function() { write(true); });
            })(i);
            var vals = el('div', 'arow', h);
            vals.style.setProperty('height', '14px');
            vals.style.setProperty('line-height', '12px');
            el('span', 'alabel', vals, '');
            for (var j = 0; j < 6; j++) {
                var lb = el('span', 'dim', vals, '0');
                lb.style.setProperty('display', 'inline-block');
                lb.style.setProperty('width', '66px');
                lb.style.setProperty('text-align', 'center');
                labels[ear].push(lb);
            }
        });
        UI.onRefresh(function() {
            ['left', 'right'].forEach(function(ear) {
                var arr = UI.getJson('audio.hearing.' + ear, [0, 0, 0, 0, 0, 0]);
                for (var i = 0; i < 6; i++) {
                    inputs[ear][i].value = String(arr[i] || 0);
                    labels[ear][i].textContent = ((arr[i] || 0) > 0 ? '+' : '') + (arr[i] || 0);
                }
            });
        });
        var hcan = el('canvas', null, h);
        var hgraph = new EqGraph(hcan, { width: 500, height: 80, range: 24, editable: false });
        hgraph.recompute = function() {
            var bins = 200;
            try {
                // The curve as set (whatever "on" says), drawn dim when off.
                var l = UI.getJson('audio.hearing.left', []), rr = UI.getJson('audio.hearing.right', []);
                var bands = [];
                var hz = [250, 500, 1000, 2000, 4000, 8000];
                for (var i = 0; i < 6; i++) {
                    bands.push({ type: 'bell', freq: hz[i], gain: l[i] || 0, q: 1.41, channel: 'left' });
                    bands.push({ type: 'bell', freq: hz[i], gain: rr[i] || 0, q: 1.41, channel: 'right' });
                }
                this.curve = { on: UI.get('audio.hearing.on') === true, preamp: 0, bands: [] };
                this.resp = out.response({ on: true, bands: bands }, bins);
            } catch (e) { this.resp = null; }
            this.draw();
        };
        UI.onRefresh(function() { hgraph.recompute(); });

        var b = section(hear.page, 'Balance', 'hearing');
        var bal = UI.slider(b, { label: 'Balance', key: 'audio.stereo.balance', min: -1, max: 1, step: 0.01, snap: 0, snapBy: 0.03,
                                 fmt: function(v) { return Math.abs(v) < 0.005 ? 'centre' : (v < 0 ? 'L ' : 'R ') + Math.round(Math.abs(v) * 100) + '%'; } });
        UI.toggle(bal.row, { label: 'Mono', key: 'audio.stereo.mono' });
    })();

    // ── Output ────────────────────────────────────────────────────────────
    var outTab = addTab('output', 'Output', ['audio.limiter', 'audio.output']);
    var limMeter, limText, inM = [], outM = [], latText, partChips = {};
    (function() {
        var l = section(outTab.page, 'Limiter', null, 'The app turns the limiter on; you choose how it catches peaks.');
        var r = el('div', 'arow', l);
        el('span', 'alabel', r, 'Mode');
        UI.select(r, { key: 'audio.limiter.mode', width: 250,
                       options: [['instant', 'Instant: no delay'], ['lookahead', 'Lookahead: 5 ms delay, smoother']] });
        var mr = el('div', 'arow', l);
        el('span', 'alabel', mr, 'Working');
        limMeter = UI.meter(mr, 200, 'gr');
        limText = el('span', 'avalue', mr, '');
        UI.slider(l, { label: 'Output gain', key: 'audio.output.gain', min: -12, max: 12, step: 0.1, snap: 0, snapBy: 0.2,
                       fmt: function(v) { return UI.dbText(v); } });

        var m = section(outTab.page, 'Levels');
        function pair(label, arr) {
            var row = el('div', 'arow', m);
            el('span', 'alabel', row, label);
            var box = el('span', null, row);
            box.style.setProperty('display', 'inline-block');
            box.style.setProperty('vertical-align', 'middle');
            box.style.setProperty('line-height', '9px');
            arr.push(UI.meter(box, 286));
            el('br', null, box);
            arr.push(UI.meter(box, 286));
        }
        pair('Into stage', inM);
        pair('Out', outM);
        var lt = el('div', 'arow', m);
        el('span', 'alabel', lt, 'Delay');
        latText = el('span', 'readout', lt, '');

        var p = section(outTab.page, 'This app allows');
        var pr = el('div', 'arow', p);
        var names = { groups: 'Groups', eq: 'Tone EQ', correction: 'Correction', hearing: 'Hearing', spatial: 'Space', dynamics: 'Dynamics' };
        (out ? out.parts : []).forEach(function(part) {
            partChips[part] = el('span', 'achip small', pr, names[part] || part);
        });
        outTab.show = function() {
            var pol = policy() || {};
            for (var k in partChips) partChips[k].className = 'achip small' + (pol[k] !== false ? ' on' : '');
        };
        outTab.tick = function(mt) {
            limMeter.set(Math.min(1, -mt.limiter / 20));
            limText.textContent = mt.limiter < -0.05 ? UI.dbText(mt.limiter) : '';
            inM[0].set(UI.meterPos(mt.in.peak[0])); inM[1].set(UI.meterPos(mt.in.peak[1]));
            outM[0].set(UI.meterPos(mt.out.peak[0])); outM[1].set(UI.meterPos(mt.out.peak[1]));
            var lat = out.latency();
            latText.textContent = 'device ' + lat.deviceMs.toFixed(1) + ' ms + limiter ' + lat.lookaheadMs.toFixed(1) + ' ms';
        };
    })();

    // ── Footer ────────────────────────────────────────────────────────────
    (function() {
        UI.toggle(footer, { label: 'Bypass', key: 'audio.bypass', title: 'Compare with every equalizer and effect set aside' });
        UI.button(footer, 'Reset this tab', function() {
            var prefixes = current.resetPrefix ? current.resetPrefix() : current.resets;
            (prefixes || []).forEach(function(p) { bro.settings.reset(p); });
            UI.refreshAll();
        }).id = 'reset-tab';
        UI.button(footer, 'Reset all', function() { bro.settings.reset('audio'); UI.refreshAll(); }).id = 'reset-all';
        var lat = el('span', null, footer);
        lat.id = 'latency';
        var lastLat = '';
        setInterval(function() {
            if (!__bro.settingsUI.isVisible() || !current) return;
            var t = '';
            try {
                var l = out.latency();
                t = l.lookaheadMs > 0 ? 'adds ' + l.lookaheadMs.toFixed(1) + ' ms' : 'adds no delay';
            } catch (e) {}
            if (t !== lastLat) { lat.textContent = t; lastLat = t; }
            if (current.tick && out) {
                var m = out.meters();
                if (m.active || current === eq) current.tick(m);
            }
        }, 50);
    })();

    // A tab the nav shows again finds the settings as they are now.
    var wasVisible = false;
    setInterval(function() {
        var v = __bro.settingsUI.isVisible();
        if (v && !wasVisible) { UI.refreshAll(); refreshPolicy(); if (current && current.show) current.show(); }
        if (!v && wasVisible && out) { UI.flush(); out.watchGroups(false); }
        wasVisible = v;
    }, 250);

    if (!out) {
        el('div', 'apolicy', pagesEl, 'Audio output is not available in this build.').style.setProperty('display', 'block');
    }
    showTab(vol);
})();
