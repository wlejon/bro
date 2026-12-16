// The Audio panel's Equalizer and Headphones tabs (system/settings/audio.html).
// Equalizer: the tone curve and each group's, on a graph over the live
// spectrum, with a band editor, presets and copying between curves.
// Headphones: a correction curve pasted in Equalizer APO's form, crossfeed,
// width and swap.
(function() {
    var AP = AudioPanel, UI = AP.UI, el = AP.el, out = AP.out;
    var CURVES = [['eq', 'Tone']].concat(AP.GROUPS);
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
        ['rumble', 'Less rumble', [{ type: 'lowcut', freq: 60, slope: 12 }, { type: 'lowshelf', freq: 120, gain: -4, q: 0.7 }]],
        ['mud', 'Less mud', [{ type: 'bell', freq: 300, gain: -3, q: 1.2 }]],
        ['air', 'More air', [{ type: 'highshelf', freq: 12000, gain: 4, q: 0.7 }]]
    ];
    var curveName = 'eq';
    function prefixOf(name) { return name === 'eq' ? 'audio.eq' : 'audio.' + name + '.eq'; }
    function labelOf(name) { return CURVES.filter(function(c) { return c[0] === name; })[0][1]; }
    function curveFromSettings() {
        var p = prefixOf(curveName);
        return { on: UI.get(p + '.on') === true, preamp: Number(UI.get(p + '.preamp')) || 0, bands: UI.getJson(p + '.bands', []) };
    }
    function writeBands(bands, now) { UI.set(prefixOf(curveName) + '.bands', bands, now); }

    // A compact slider not bound to a key: the band editor's.
    function mini(parent, label, min, max, step, fmt, toUi, fromUi, onInput, width) {
        toUi = toUi || function(v) { return v; };
        fromUi = fromUi || function(v) { return v; };
        var wrap = UI.css(el('span', null, parent), { display: 'inline-block', 'margin-right': '14px' });
        el('span', 'muted', wrap, label + '  ');
        var input = el('input', null, wrap);
        input.type = 'range'; input.min = String(min); input.max = String(max); input.step = String(step);
        input.style.setProperty('width', (width || 120) + 'px');
        var v = UI.css(el('span', 'readout', wrap), { display: 'inline-block', width: '62px', 'text-align': 'right' });
        function fire(now) { var x = fromUi(Number(input.value)); v.textContent = fmt(x); onInput(x, now); }
        input.addEventListener('input', function() { fire(false); });
        input.addEventListener('change', function() { fire(true); });
        return { row: wrap, input: input, setValue: function(x) { input.value = String(toUi(x)); v.textContent = fmt(x); } };
    }
    function freqToUi(f) { return Math.log(f / 20) / Math.log(1000) * 1000; }
    function uiToFreq(u) { return Math.round(20 * Math.pow(1000, u / 1000)); }
    function qToUi(q) { return Math.log(q / 0.1) / Math.log(200) * 1000; }
    function uiToQ(u) { return Math.round(0.1 * Math.pow(200, u / 1000) * 100) / 100; }

    // ── Equalizer ─────────────────────────────────────────────────────────
    var eq = AP.addTab('eq', 'Equalizer', {
        resets: function() { return [prefixOf(curveName)]; }
    });
    var graph, curveSeg, curveOn, curveGroup, bandBox, bandHint, ctl = {};

    function band() { return graph && graph.curve.bands[graph.selected]; }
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
        ctl.title.textContent = 'Band ' + (i + 1);
        ctl.type.refresh();
        ctl.channel.refresh();
        ctl.on.refresh();
        ctl.freq.setValue(b.freq || 1000);
        ctl.gain.setValue(b.gain || 0);
        ctl.gain.row.style.setProperty('opacity', gainless ? '0.35' : '1');
        ctl.q.setValue(b.q || 0.707);
        ctl.q.row.style.setProperty('display', cut ? 'none' : 'inline-block');
        ctl.slope.el.style.setProperty('display', cut ? 'inline-block' : 'none');
        ctl.slope.refresh();
    }

    AP.selectCurve = function(name) {
        curveName = name;
        if (!graph) return;
        graph.selected = -1;
        graph.setCurve(curveFromSettings());
        curveGroup.head.firstChild.textContent = name === 'eq' ? 'Tone, over everything' : labelOf(name) + ' only';
        curveOn.refresh();
        curveSeg.refresh();
        curveGroup.refresh();
        showBand(-1);
        AP.refreshPolicy();
    };

    (function() {
        var top = el('div', 'row', eq.page);
        top.style.setProperty('margin-bottom', '8px');
        curveSeg = UI.seg(top, { options: CURVES, get: function() { return curveName; }, set: function(v) { AP.selectCurve(v); } });

        curveGroup = AP.group(eq.page, {
            title: 'Tone, over everything', part: function() { return curveName === 'eq' ? 'eq' : 'groups'; },
            toggle: { label: 'On', get: function() { return UI.get(prefixOf(curveName) + '.on') === true; },
                      set: function(v) { UI.set(prefixOf(curveName) + '.on', v, true); graph.setCurve(curveFromSettings()); } }
        });
        curveOn = curveGroup;
        var s = curveGroup.body;
        var canvas = el('canvas', null, s);
        graph = new EqGraph(canvas, {
            width: 500, height: 200, range: 18,
            onChange: function(curve, final) { writeBands(curve.bands, final); showBand(graph.selected); },
            onSelect: function(i) { showBand(i); }
        });

        var editor = UI.css(el('div', null, s), { height: '64px', 'padding-top': '6px' });
        bandHint = UI.css(el('div', 'group-hint', editor), { 'line-height': '19px', margin: '4px 0 0 0' });
        el('div', null, bandHint, 'Drag a node to move a band: across for frequency, up and down for gain. Click one to edit it.');
        el('div', null, bandHint, 'Double-click empty ground to add a band. The wheel over a node changes its width, or a cut\'s slope.');
        bandBox = el('div', null, editor);
        var r1 = el('div', 'row', bandBox);
        ctl.title = UI.css(el('span', 'readout', r1, 'Band'), { display: 'inline-block', width: '58px', 'font-weight': '600' });
        ctl.type = UI.select(r1, { options: [['bell', 'Bell'], ['lowshelf', 'Low shelf'], ['highshelf', 'High shelf'],
                                              ['lowcut', 'Low cut'], ['highcut', 'High cut'], ['notch', 'Notch'], ['bandpass', 'Band pass']],
                                   get: function() { var b = band(); return b ? b.type || 'bell' : 'bell'; },
                                   set: function(v) { editBand(function(b) { b.type = v; }, true); showBand(graph.selected); } });
        UI.spacer(r1, 6);
        ctl.channel = UI.select(r1, { options: [['both', 'Both ears'], ['left', 'Left ear'], ['right', 'Right ear'], ['mid', 'Mid'], ['side', 'Side']],
                                      get: function() { var b = band(); return b ? b.channel || 'both' : 'both'; },
                                      set: function(v) { editBand(function(b) { b.channel = v; }, true); } });
        UI.spacer(r1, 10);
        ctl.on = UI.toggle(r1, { label: 'On', get: function() { var b = band(); return !b || b.on !== false; },
                                 set: function(v) { editBand(function(b) { b.on = v; }, true); } });
        UI.button(r1, 'Remove band', function() {
            var i = graph.selected;
            if (i < 0) return;
            graph.curve.bands.splice(i, 1);
            graph.selected = -1;
            graph.recompute();
            writeBands(graph.curve.bands, true);
            showBand(-1);
        }, 'small ghost');
        var r2 = el('div', 'row', bandBox);
        UI.spacer(r2, 58);
        ctl.freq = mini(r2, 'Freq', 0, 1000, 1, UI.hzText, freqToUi, uiToFreq, function(v, now) { editBand(function(b) { b.freq = v; }, now); });
        ctl.gain = mini(r2, 'Gain', -18, 18, 0.1, function(v) { return UI.dbText(v); }, null, null, function(v, now) { editBand(function(b) { b.gain = v; }, now); });
        ctl.q = mini(r2, 'Width', 0, 1000, 1, function(v) { return 'Q ' + v.toFixed(2); }, qToUi, uiToQ, function(v, now) { editBand(function(b) { b.q = v; }, now); });
        ctl.slope = UI.select(r2, { options: [[6, '6 dB/oct'], [12, '12 dB/oct'], [18, '18 dB/oct'], [24, '24 dB/oct'], [36, '36 dB/oct'], [48, '48 dB/oct']],
                                    get: function() { var b = band(); return b ? b.slope || 12 : 12; },
                                    set: function(v) { editBand(function(b) { b.slope = Number(v); }, true); } });

        var bottom = UI.css(el('div', 'row', s), { 'margin-top': '4px' });
        var pre = mini(bottom, 'Preamp', -18, 6, 0.1, function(v) { return UI.dbText(v); }, null, null,
                       function(v, now) { UI.set(prefixOf(curveName) + '.preamp', v, now); graph.curve.preamp = v; graph.recompute(); });
        UI.onRefresh(function() { pre.setValue(Number(UI.get(prefixOf(curveName) + '.preamp')) || 0); });
        UI.select(bottom, { options: [['', 'Presets…']].concat(PRESETS.map(function(p) { return [p[0], p[1]]; })), width: 140,
                            get: function() { return ''; },
                            set: function(v) {
                                var p = PRESETS.filter(function(x) { return x[0] === v; })[0];
                                if (!p) return;
                                var before = UI.getJson(prefixOf(curveName) + '.bands', []);
                                writeBands(p[2].map(function(b) { var c = {}; for (var k in b) c[k] = b[k]; return c; }), true);
                                UI.set(prefixOf(curveName) + '.on', true, true);
                                AP.selectCurve(curveName);
                                var name = curveName;
                                UI.toast(p[1] + ' on ' + labelOf(name) + '.', 'Undo', function() {
                                    UI.set(prefixOf(name) + '.bands', before, true);
                                    AP.selectCurve(name);
                                });
                            } });
        UI.spacer(bottom, 6);
        UI.select(bottom, { options: [['', 'Copy to…']].concat(CURVES), width: 120,
                            get: function() { return ''; },
                            set: function(v) {
                                if (!v || v === curveName) return;
                                var from = prefixOf(curveName), to = prefixOf(v);
                                UI.flush();
                                var keep = bro.settings.getUser(to);
                                ['on', 'preamp', 'bands'].forEach(function(k) { bro.settings.set(to + '.' + k, bro.settings.get(from + '.' + k)); });
                                UI.toast(labelOf(curveName) + ' copied to ' + labelOf(v) + '.', 'Undo', function() {
                                    bro.settings.reset(to);
                                    for (var k in keep) bro.settings.set(k, keep[k]);
                                    UI.refreshAll();
                                });
                                UI.refreshAll();
                            } });
        UI.onRefresh(function() { if (graph) { graph.setCurve(curveFromSettings()); showBand(graph.selected); } });

        eq.show = function() { AP.selectCurve(curveName); };
        eq.tickIdle = true;
        eq.tick = function() {
            var spec = out ? out.spectrum('out', 140, 20, 20000) : null;
            if (spec) graph.setSpectrum(spec);
        };
        eq.resize = function(w, h) { graph.resize(w - 30, Math.max(150, Math.min(340, h - 250))); };
    })();

    // ── Headphones ────────────────────────────────────────────────────────
    var hp = AP.addTab('headphones', 'Headphones', {
        what: 'headphone settings',
        resets: function() { return ['audio.correction', 'audio.crossfeed', 'audio.stereo.width', 'audio.stereo.swap']; }
    });
    (function() {
        var cg = AP.group(hp.page, { title: 'Correction', part: 'correction', key: 'audio.correction.on', switchLabel: 'On',
                                     hint: 'A measured correction for your headphones flattens their sound. Paste one in Equalizer APO\'s form (AutoEq publishes one for most headphones).' });
        var c = cg.body;
        var name = UI.css(el('div', 'readout', c), { 'margin-bottom': '6px' });
        UI.onRefresh(function() {
            var n = UI.get('audio.correction.name');
            var bands = UI.getJson('audio.correction.bands', []);
            name.textContent = bands.length ? (n || 'Custom') + '  ·  ' + bands.length + ' filters, preamp ' + UI.dbText(Number(UI.get('audio.correction.preamp')) || 0)
                                            : 'None loaded';
        });
        var ccan = el('canvas', null, c);
        var cgraph = new EqGraph(ccan, { width: 500, height: 100, range: 12, editable: false });
        function corr() {
            return { on: UI.get('audio.correction.on') === true, preamp: Number(UI.get('audio.correction.preamp')) || 0,
                     bands: UI.getJson('audio.correction.bands', []) };
        }
        UI.onRefresh(function() { cgraph.setCurve(corr()); });
        var ta = UI.css(el('textarea', null, c), { height: '58px', 'margin-top': '8px' });
        ta.setAttribute('placeholder', 'Preamp: -6.2 dB\nFilter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70\n...');
        var r2 = UI.css(el('div', 'row', c), { 'margin-top': '4px' });
        var status = el('span', 'muted');
        UI.button(r2, 'Load pasted', function() {
            try {
                var curve = out.parseCorrection(ta.value || '');
                var first = (ta.value.split('\n')[0] || '').replace(/^#\s*/, '').trim();
                var keep = bro.settings.getUser('audio.correction');
                UI.set('audio.correction.bands', curve.bands, true);
                UI.set('audio.correction.preamp', curve.preamp, true);
                UI.set('audio.correction.name', /^(preamp|filter)/i.test(first) ? 'Custom' : first.slice(0, 40), true);
                UI.set('audio.correction.on', true, true);
                status.textContent = '';
                ta.value = '';
                UI.refreshAll();
                UI.toast('Loaded ' + curve.bands.length + ' filters.', 'Undo', function() {
                    bro.settings.reset('audio.correction');
                    for (var k in keep) bro.settings.set(k, keep[k]);
                    UI.refreshAll();
                });
            } catch (e) {
                status.textContent = String(e && e.message || e).replace(/^.*parseCorrection: /, '');
            }
        }, 'primary');
        r2.appendChild(status);

        var sg = AP.group(hp.page, { title: 'Crossfeed', part: 'spatial', key: 'audio.crossfeed.on', switchLabel: 'On',
                                     hint: 'Each ear hears a little of the other side, low and late, as from speakers: hard-panned sound stops sitting inside one ear.' });
        UI.slider(sg.body, { label: 'Amount', key: 'audio.crossfeed.amount', min: 0, max: 1, step: 0.01,
                             fmt: function(v) { return v < 0.34 ? 'slight' : v < 0.67 ? 'medium' : 'strong'; } });
        var wg = AP.group(hp.page, { title: 'Stereo', part: 'spatial' });
        UI.slider(wg.body, { label: 'Width', key: 'audio.stereo.width', min: 0, max: 2, step: 0.01, snap: 1, snapBy: 0.04,
                             fmt: function(v) { return v < 0.005 ? 'mono' : UI.pctText(v); } });
        var sr = el('div', 'row', wg.body);
        el('span', 'label', sr, '');
        UI.toggle(sr, { label: 'Swap left and right', key: 'audio.stereo.swap' });

        hp.resize = function(w) { cgraph.resize(w - 30, 100); ta.style.setProperty('width', (w - 30) + 'px'); };
    })();
})();
