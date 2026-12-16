// The Audio panel's Dynamics tab (system/settings/audio.html): the last ten
// seconds of loudness in and out and what each stage did, night mode with
// its law drawn live, and the leveller.
(function() {
    var AP = AudioPanel, UI = AP.UI, el = AP.el, out = AP.out;

    var dyn = AP.addTab('dynamics', 'Dynamics', {
        what: 'night mode and leveller', resets: function() { return ['audio.night', 'audio.leveller']; }
    });

    function logSlider(parent, label, key, lo, hi, fmt, width) {
        return UI.slider(parent, {
            label: label, key: key, min: 0, max: 1000, step: 1, labelWidth: 120, width: width,
            toUi: function(v) { return Math.log(v / lo) / Math.log(hi / lo) * 1000; },
            fromUi: function(u) { var v = lo * Math.pow(hi / lo, u / 1000); return v < 10 ? Math.round(v * 10) / 10 : Math.round(v); },
            fmt: fmt
        });
    }
    function ms(v) { return v >= 1000 ? (v / 1000).toFixed(1) + ' s' : Math.round(v) + ' ms'; }

    var history, transfer, nightSliders = [], levSliders = [], stats = {}, levMeter, levText, nightOn;

    (function() {
        var hg = UI.group(dyn.page, { title: 'The last ten seconds',
                                      hint: 'Loudness going in and coming out, and how far each stage turns the sound up or down.' });
        history = new AudioPlots.HistoryPlot(el('canvas', null, hg.body), { width: 500, height: 150 });
        var sr = UI.css(el('div', 'row', hg.body), { 'margin-top': '4px' });
        [['in', 'In'], ['out', 'Out'], ['night', 'Night mode'], ['lev', 'Leveller'], ['lim', 'Limiter']].forEach(function(s) {
            var st = el('span', 'stat', sr, s[1]);
            stats[s[0]] = el('b', null, st, '–');
        });
        AP.onMeters(function(m) { history.push(m, AP.current() === dyn); });

        var ng = AP.group(dyn.page, { title: 'Night mode', part: 'dynamics', key: 'audio.night.on', switchLabel: 'On',
                                      hint: 'Brings loud moments down and quiet ones up, judged against the mix\'s own level: for late nights, thin walls and noisy rooms.' });
        nightOn = ng;
        var cols = el('div', 'cols', ng.body);
        var left = el('div', 'col', cols);
        var right = UI.css(el('div', 'col', cols), { 'margin-left': '16px' });
        var pr = el('div', 'row', left);
        UI.css(el('span', 'label', pr, 'Strength'), { width: '120px' });
        var STRENGTHS = [['gentle', 'Gentle', 0.3, 0.3], ['medium', 'Medium', 0.5, 0.5], ['strong', 'Strong', 0.85, 0.8], ['speech', 'Voices up', 0.6, 0.95]];
        UI.seg(pr, {
            options: STRENGTHS.map(function(s) { return [s[0], s[1]]; }).concat([['custom', 'Custom']]),
            get: function() {
                var c = Number(UI.get('audio.night.compress')), l = Number(UI.get('audio.night.lift'));
                for (var i = 0; i < STRENGTHS.length; i++)
                    if (Math.abs(STRENGTHS[i][2] - c) < 0.005 && Math.abs(STRENGTHS[i][3] - l) < 0.005) return STRENGTHS[i][0];
                return 'custom';
            },
            set: function(v) {
                var s = STRENGTHS.filter(function(x) { return x[0] === v; })[0];
                if (!s) return;
                UI.set('audio.night.compress', s[2], true);
                UI.set('audio.night.lift', s[3], true);
                UI.refreshAll();
                transfer.recompute();
            }
        });
        function changed() { transfer.recompute(); }
        nightSliders.push(UI.slider(left, { label: 'Loud comes down', key: 'audio.night.compress', min: 0, max: 1, step: 0.01, labelWidth: 120,
                                            fmt: UI.pctText, onInput: changed }));
        nightSliders.push(UI.slider(left, { label: 'Quiet comes up', key: 'audio.night.lift', min: 0, max: 1, step: 0.01, labelWidth: 120,
                                            fmt: UI.pctText, onInput: changed }));
        nightSliders.push(logSlider(left, 'Acts in', 'audio.night.attack', 1, 200, ms));
        nightSliders.push(logSlider(left, 'Lets go in', 'audio.night.release', 20, 3000, ms));
        nightSliders.push(logSlider(left, 'Judges over', 'audio.night.window', 0.5, 20, function(v) { return v.toFixed(1) + ' s'; }));
        transfer = new AudioPlots.TransferPlot(el('canvas', null, right), { width: 200, height: 200 });
        UI.onRefresh(function() { transfer.on = UI.get('audio.night.on') === true; transfer.recompute(); });

        var lg = AP.group(dyn.page, { title: 'Leveller', part: 'dynamics', key: 'audio.leveller.on', switchLabel: 'On',
                                      hint: 'Steers the loudness toward a target, slowly, so one scene or app is not much louder than the next.' });
        levSliders.push(UI.slider(lg.body, { label: 'Target', key: 'audio.leveller.target', min: -36, max: -10, step: 0.5, labelWidth: 120,
                                             fmt: function(v) { return Math.round(v) + ' LUFS'; } }));
        levSliders.push(UI.slider(lg.body, { label: 'Most boost', key: 'audio.leveller.maxBoost', min: 0, max: 24, step: 0.5, labelWidth: 120,
                                             fmt: function(v) { return '+' + v.toFixed(1) + ' dB'; } }));
        levSliders.push(UI.slider(lg.body, { label: 'Most cut', key: 'audio.leveller.maxCut', min: 0, max: 24, step: 0.5, labelWidth: 120,
                                             fmt: function(v) { return '−' + v.toFixed(1) + ' dB'; } }));
        levSliders.push(logSlider(lg.body, 'Speed', 'audio.leveller.speed', 0.25, 4, function(v) {
            return v < 0.6 ? 'slow' : v < 1.6 ? (Math.abs(v - 1) < 0.05 ? 'normal' : v.toFixed(2) + '×') : 'fast';
        }));
        var gr = el('div', 'row', lg.body);
        UI.css(el('span', 'label', gr, 'Gain now'), { width: '120px' });
        levMeter = UI.meter(gr, 220);
        levText = UI.css(el('span', 'value', gr, ''), { 'margin-left': '8px' });
    })();

    function lufs(v) { return v > -69 ? v.toFixed(1) + ' LUFS' : 'silent'; }

    dyn.tickIdle = true;
    dyn.tick = function(m) {
        stats['in'].textContent = m.active ? lufs(m.loudnessIn) : '–';
        stats.out.textContent = m.active ? lufs(m.loudness) : '–';
        stats.night.textContent = m.nightMode && Math.abs(m.nightMode.gain) > 0.05 ? UI.dbText(m.nightMode.gain) : '–';
        stats.lev.textContent = Math.abs(m.leveller) > 0.05 ? UI.dbText(m.leveller) : '–';
        stats.lim.textContent = m.limiter < -0.05 ? UI.dbText(m.limiter) : '–';
        transfer.setNow(m.nightMode);
        levMeter.set((m.leveller + 24) / 48);
        levText.textContent = UI.dbText(m.leveller);
    };
    dyn.show = function() { transfer.recompute(); };
    dyn.resize = function(w) {
        history.resize(w - 30, 150);
        var side = Math.max(170, Math.min(250, Math.round((w - 30) * 0.34)));
        transfer.resize(side, side);
        var sw = Math.max(110, Math.min(300, w - 30 - side - 16 - 120 -84 - 8));
        nightSliders.forEach(function(s) { s.input.style.setProperty('width', sw + 'px'); });
        levSliders.forEach(function(s) { s.input.style.setProperty('width', Math.max(140, Math.min(360, w - 30 - 120 -84)) + 'px'); });
    };
})();
