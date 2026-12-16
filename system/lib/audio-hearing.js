// The Audio panel's Hearing tab (system/settings/audio.html): compensation
// per ear on an audiogram, how much of it applies and to which sound, a
// hearing test that measures where each ear hears less, and balance.
(function() {
    var AP = AudioPanel, UI = AP.UI, el = AP.el, out = AP.out;
    var HZ = out ? out.hearingHz : [125, 250, 500, 1000, 2000, 3000, 4000, 6000, 8000];
    var ZERO = HZ.map(function() { return 0; });
    // The quietest tone a young ear hears at each frequency (ISO 226:2003,
    // dB SPL): a test's thresholds are read against it, so the low end's
    // natural quietness does not read as a loss.
    var NORMAL = { 125: 22.1, 250: 11.4, 500: 4.4, 1000: 2.4, 2000: -1.3, 3000: -5.6, 4000: -5.4, 6000: 4.6, 8000: 12.6 };

    var hear = AP.addTab('hearing', 'Hearing', {
        what: 'hearing settings', resets: function() { return ['audio.hearing', 'audio.stereo.mono', 'audio.stereo.balance']; }
    });
    var editor, mixText, sliders = [], testUi = {};

    function values(ear) { var v = UI.getJson('audio.hearing.' + ear, ZERO); return HZ.map(function(_, i) { return Number(v[i]) || 0; }); }

    (function() {
        var cg = AP.group(hear.page, { title: 'Compensation', part: 'hearing', key: 'audio.hearing.on', switchLabel: 'On',
                                       hint: 'Turns up the frequencies each ear hears less, drawn as an audiogram: lower where you hear less. O is the right ear, X the left.' });
        var top = el('div', 'row', cg.body);
        UI.css(el('span', 'label', top, 'Edit'), { width: '120px' });
        UI.seg(top, { options: [['left', 'Left ear'], ['both', 'Both'], ['right', 'Right ear']],
                      get: function() { return editor ? editor.active : 'both'; },
                      set: function(v) { editor.active = v; editor.draw(); } });
        UI.spacer(top, 12);
        UI.button(top, 'Left → right', function() { copyEar('left', 'right'); }, 'small ghost');
        UI.button(top, 'Right → left', function() { copyEar('right', 'left'); }, 'small ghost');

        editor = new AudioPlots.AudiogramEditor(el('canvas', null, cg.body), {
            width: 500, height: 200, hz: HZ,
            onChange: function(ear, i, v, final) {
                var arr = values(ear);
                arr[i] = v;
                UI.set('audio.hearing.' + ear, arr, final);
            }
        });
        UI.onRefresh(function() {
            editor.set(values('left'), values('right'));
            editor.on = UI.get('audio.hearing.on') === true;
            editor.draw();
        });
        var sg = el('div', null, cg.body);
        sg.style.setProperty('margin-top', '8px');
        sliders.push(UI.slider(sg, { label: 'Strength', key: 'audio.hearing.strength', min: 0, max: 1, step: 0.01, labelWidth: 120,
                                     fmt: function(v) { return Math.abs(v - 0.5) < 0.005 ? 'half' : UI.pctText(v); } }));
        var cs = UI.slider(sg, { label: 'Loud gets less', key: 'audio.hearing.compress', min: 0, max: 1, step: 0.01, labelWidth: 120, fmt: UI.pctText });
        sliders.push(cs);
        mixText = UI.css(el('span', 'muted', cs.row, ''), { 'margin-left': '4px' });
        el('div', 'group-hint', sg, 'Strength scales every band (fittings often give half of what was measured). Loud gets less spares loud moments the boost, since a loss matters most to quiet sound.');
    })();

    function copyEar(from, to) {
        var keep = values(to);
        UI.set('audio.hearing.' + to, values(from), true);
        UI.refreshAll();
        UI.toast('Copied the ' + from + ' ear to the ' + to + '.', 'Undo', function() {
            UI.set('audio.hearing.' + to, keep, true);
            UI.refreshAll();
        });
    }

    // ── Hearing test ──────────────────────────────────────────────────────
    // For each ear and frequency (1 kHz up, then down) a pulsed tone climbs
    // 5 dB a step from very quiet until "I hear it", drops 10 dB and climbs
    // again in 2.5 dB steps; the threshold is the mean of the two. The
    // thresholds against NORMAL, less the best, are where that ear hears less.
    var ORDER = [3, 4, 5, 6, 7, 8, 2, 1, 0];
    var TICK_MS = 50;
    var START = -85, CEILING = -12, STEP_MS = 900;
    var test = null;

    (function() {
        var tg = AP.group(hear.page, { title: 'Hearing test', part: 'hearing',
                                       hint: 'Finds where each ear hears less, in about five minutes. Use your headphones in a quiet room. It measures you against yourself, not as a doctor would.' });
        testUi.idle = el('div', null, tg.body);
        var r = el('div', 'row', testUi.idle);
        UI.button(r, 'Play a reference tone', function() {
            if (testUi.refOn) { out.testTone(null); testUi.refOn = false; testUi.refBtn.textContent = 'Play a reference tone'; return; }
            out.testTone({ freq: 1000, level: -30, ear: 'both' });
            testUi.refOn = true;
            testUi.refBtn.textContent = 'Stop the reference';
        }, 'ghost');
        testUi.refBtn = r.lastChild;
        el('span', 'muted', r, 'Set your volume so this is clear but soft, then leave it.');
        var r2 = el('div', 'row', testUi.idle);
        UI.button(r2, 'Start the test', function() { startTest(); }, 'primary').id = 'hearing-test-start';

        testUi.run = UI.css(el('div', null, tg.body), { display: 'none' });
        var line = el('div', 'row', testUi.run);
        testUi.what = el('span', 'bigtone', line, '');
        UI.spacer(line, 14);
        testUi.step = el('span', 'muted', line, '');
        var lv = el('div', 'row', testUi.run);
        UI.css(el('span', 'label', lv, 'Tone'), { width: '120px' });
        testUi.bar = UI.css(el('span', 'levelbar', lv), { width: '260px' });
        testUi.fill = el('span', 'fill', testUi.bar);
        var act = UI.css(el('div', 'row', testUi.run), { height: '44px', 'line-height': '44px' });
        var heard = UI.button(act, 'I hear it   (Space)', function() { heardIt(); }, 'primary');
        heard.id = 'hearing-test-heard';
        UI.css(heard, { padding: '8px 22px', 'font-size': '14px' });
        UI.button(act, 'Stop', function() { stopTest(false); }, 'ghost');

        testUi.done = UI.css(el('div', null, tg.body), { display: 'none' });
        testUi.summary = el('div', 'readout', testUi.done);
        var dr = el('div', 'row', testUi.done);
        UI.button(dr, 'Use these', function() { applyResult(); }, 'primary').id = 'hearing-test-apply';
        UI.button(dr, 'Discard', function() { editor.setMeasured(null); showTestUi('idle'); }, 'ghost');
        el('span', 'muted', dr, 'The faint marks show what was measured.');
    })();

    function showTestUi(which) {
        testUi.idle.style.setProperty('display', which === 'idle' ? 'block' : 'none');
        testUi.run.style.setProperty('display', which === 'run' ? 'block' : 'none');
        testUi.done.style.setProperty('display', which === 'done' ? 'block' : 'none');
    }

    function startTest() {
        if (!out) return;
        testUi.refOn = false;
        testUi.refBtn.textContent = 'Play a reference tone';
        // Time is counted in the test's own ticks (TICK_MS each).
        test = { ears: ['left', 'right'], ear: 0, k: 0, pass: 1, level: START, first: null, clock: 0, last: 0,
                 pauseUntil: 800, result: { left: HZ.map(function() { return null; }), right: HZ.map(function() { return null; }) } };
        showTestUi('run');
        play();
    }
    function freqIndex() { return ORDER[test.k]; }
    function play() {
        // A pause plays the tone silent, so the program stays away throughout.
        var paused = test.clock < test.pauseUntil;
        out.testTone({ freq: HZ[freqIndex()], level: paused ? -120 : test.level, ear: test.ears[test.ear] });
        var f = HZ[freqIndex()];
        testUi.what.textContent = (test.ears[test.ear] === 'left' ? 'Left ear' : 'Right ear') + ',  ' + (f >= 1000 ? f / 1000 + ' kHz' : f + ' Hz');
        var done = test.ear * ORDER.length + test.k;
        testUi.step.textContent = (done + 1) + ' of ' + (ORDER.length * test.ears.length) + (test.pass === 2 ? ', checking' : '');
        testUi.fill.style.setProperty('width', Math.round(260 * (test.level - START) / (CEILING - START)) + 'px');
    }
    function record(threshold) {
        test.result[test.ears[test.ear]][freqIndex()] = threshold;
        test.k++;
        if (test.k >= ORDER.length) { test.k = 0; test.ear++; }
        if (test.ear >= test.ears.length) { stopTest(true); return; }
        test.pass = 1;
        test.level = START;
        test.first = null;
        test.last = test.clock;
        test.pauseUntil = test.clock + 700;
        play();
    }
    function heardIt() {
        if (!test || test.clock < test.pauseUntil) return;
        if (test.pass === 1) {
            test.first = test.level;
            test.pass = 2;
            test.level = Math.max(START, test.level - 10);
            test.last = test.clock;
            test.pauseUntil = test.clock + 500;
            play();
        } else {
            record((test.first + test.level) / 2);
        }
    }
    function tickTest() {
        if (!test) return;
        test.clock += TICK_MS;
        var now = test.clock;
        if (now < test.pauseUntil) { play(); return; }
        if (now - test.last < STEP_MS) { play(); return; }
        test.last = now;
        test.level += test.pass === 1 ? 5 : 2.5;
        if (test.level > CEILING) { record(test.pass === 2 && test.first !== null ? test.first : CEILING); return; }
        play();
    }
    function stopTest(finished) {
        if (out) out.testTone(null);
        if (!finished || !test) { test = null; showTestUi('idle'); return; }
        // Hearing level per ear and frequency, then less the best of all.
        var hl = { left: [], right: [] }, best = 1e9;
        ['left', 'right'].forEach(function(ear) {
            for (var i = 0; i < HZ.length; i++) {
                var t = test.result[ear][i];
                hl[ear][i] = t === null ? null : t - NORMAL[HZ[i]];
                if (hl[ear][i] !== null) best = Math.min(best, hl[ear][i]);
            }
        });
        var loss = { left: [], right: [] }, worst = { left: 0, right: 0 };
        ['left', 'right'].forEach(function(ear) {
            for (var i = 0; i < HZ.length; i++) {
                var v = hl[ear][i] === null ? 0 : Math.min(24, Math.round((hl[ear][i] - best) * 2) / 2);
                loss[ear][i] = v;
                worst[ear] = Math.max(worst[ear], v);
            }
        });
        test = null;
        testUi.loss = loss;
        editor.setMeasured(loss);
        testUi.summary.textContent = 'Measured. Most below your best: left ear ' + worst.left.toFixed(1) + ' dB, right ear ' + worst.right.toFixed(1) +
                                     ' dB. "Use these" sets them as your compensation at half strength.';
        showTestUi('done');
    }
    function applyResult() {
        if (!testUi.loss) return;
        UI.flush();
        var keep = bro.settings.getUser('audio.hearing');
        UI.set('audio.hearing.left', testUi.loss.left, true);
        UI.set('audio.hearing.right', testUi.loss.right, true);
        UI.set('audio.hearing.strength', 0.5, true);
        UI.set('audio.hearing.on', true, true);
        editor.setMeasured(null);
        showTestUi('idle');
        UI.refreshAll();
        UI.toast('Compensation set from the test.', 'Undo', function() {
            bro.settings.reset('audio.hearing');
            for (var k in keep) bro.settings.set(k, keep[k]);
            UI.refreshAll();
        });
    }
    setInterval(tickTest, TICK_MS);
    window.addEventListener('keydown', function(e) {
        if (!test || e.key !== ' ') return;
        e.preventDefault();
        heardIt();
    }, true);

    // ── Balance ───────────────────────────────────────────────────────────
    (function() {
        var b = AP.group(hear.page, { title: 'Balance', part: 'hearing' });
        sliders.push(UI.slider(b.body, { label: 'Balance', key: 'audio.stereo.balance', min: -1, max: 1, step: 0.01, snap: 0, snapBy: 0.03, labelWidth: 120,
                                         fmt: function(v) { return Math.abs(v) < 0.005 ? 'centre' : (v < 0 ? 'left ' : 'right ') + Math.round(Math.abs(v) * 100) + '%'; } }));
        var r = el('div', 'row', b.body);
        UI.css(el('span', 'label', r, ''), { width: '120px' });
        UI.toggle(r, { label: 'Mono: both ears hear everything', key: 'audio.stereo.mono' });
    })();

    hear.tickIdle = true;
    hear.tick = function(m) {
        var c = Number(UI.get('audio.hearing.compress')) || 0;
        mixText.textContent = c > 0 && UI.get('audio.hearing.on') === true && m.active ? 'now ' + Math.round(m.hearingMix * 100) + '% of it' : '';
    };
    hear.hide = function() { if (test) stopTest(false); if (testUi.refOn && out) { out.testTone(null); testUi.refOn = false; testUi.refBtn.textContent = 'Play a reference tone'; } };
    hear.resize = function(w) {
        editor.resize(w - 30, 210);
        sliders.forEach(function(s) { s.input.style.setProperty('width', Math.max(140, Math.min(360, w - 30 - 120 -84 - 90)) + 'px'); });
    };
})();
