// The Video panel's Picture tab (system/settings/video.html): the viewer's
// picture over the whole window (graphics.picture.*, the presenter's picture
// pass: this panel too, so a change shows at once), a calibration pattern to
// set it by, and colour vision (graphics.colorVision.*) with a short test
// that suggests a filter.
(function() {
    var VP = VideoPanel, UI = VP.UI, el = VP.el, out = VP.out;

    var tab = VP.addTab('picture', 'Picture', {
        what: 'picture settings', resets: function() { return ['graphics.picture', 'graphics.colorVision']; }
    });
    function key(k) { return 'graphics.picture.' + k; }
    function srgb(v) {   // linear 0..1 to an 8-bit sRGB level
        v = Math.max(0, Math.min(1, v));
        return Math.round(255 * (v <= 0.0031308 ? v * 12.92 : 1.055 * Math.pow(v, 1 / 2.4) - 0.055));
    }
    function rgb(r, g, b) { return 'rgb(' + r + ',' + g + ',' + b + ')'; }

    var sliders = [], pattern, testCanvas, testText, useBtn, suggestion = null, savedPolicy = null;

    // ── Calibration pattern ──────────────────────────────────────────────
    function drawPattern(w) {
        var h = 132;
        pattern.width = w; pattern.height = h;
        pattern.style.setProperty('width', w + 'px');
        pattern.style.setProperty('height', h + 'px');
        var g = pattern.getContext('2d');
        g.fillStyle = '#000'; g.fillRect(0, 0, w, h);
        var n = 16, cw = w / n, i;
        for (i = 0; i < n; i++) {   // grey steps
            var v = Math.round(i * 255 / (n - 1));
            g.fillStyle = rgb(v, v, v);
            g.fillRect(Math.floor(i * cw), 0, Math.ceil(cw), 34);
        }
        var half = w / 2, steps = 10, sw = half / steps;
        for (i = 0; i < steps; i++) {   // near black: 0, 3, 6 ... on black
            var b = i * 3;
            g.fillStyle = rgb(b, b, b);
            g.fillRect(Math.floor(i * sw) + 4, 42, Math.ceil(sw) - 8, 30);
        }
        g.fillStyle = '#fff'; g.fillRect(half, 38, half, 38);
        for (i = 0; i < steps; i++) {   // near white: 255, 252 ... on white
            var c = 255 - i * 3;
            g.fillStyle = rgb(c, c, c);
            g.fillRect(half + Math.floor(i * sw) + 4, 42, Math.ceil(sw) - 8, 30);
        }
        var bars = [[255, 0, 0], [255, 255, 0], [0, 255, 0], [0, 255, 255], [0, 0, 255], [255, 0, 255], [224, 172, 140], [141, 85, 36]];
        var bw = w / bars.length;
        for (i = 0; i < bars.length; i++) {
            g.fillStyle = rgb(bars[i][0], bars[i][1], bars[i][2]);
            g.fillRect(Math.floor(i * bw), 80, Math.ceil(bw), 26);
        }
        for (var x = 0; x < w; x++) {   // a smooth ramp, for banding
            var t = srgb(x / (w - 1));
            g.fillStyle = rgb(t, t, t);
            g.fillRect(x, 110, 1, 22);
        }
    }

    // ── Colour-vision test ───────────────────────────────────────────────
    // Each row: pairs of colours that differ only along what one kind of
    // weak cone confuses (the direction its simulation flattens), strong to
    // faint. Click the faintest pair that still looks like two colours.
    var AXES = [['protan', 'Red'], ['deutan', 'Green'], ['tritan', 'Blue']];
    var SIM = {
        protan: [[0.152286, 1.052583, -0.204868], [0.114503, 0.786281, 0.099216], [-0.003882, -0.048116, 1.051998]],
        deutan: [[0.367322, 0.860646, -0.227968], [0.280085, 0.672501, 0.047413], [-0.011820, 0.042940, 0.968881]],
        tritan: [[1.255528, -0.076749, -0.178779], [-0.078411, 0.930809, 0.147602], [0.004733, 0.691367, 0.303900]]
    };
    var AMOUNTS = [0.16, 0.10, 0.065, 0.04, 0.025, 0.014];
    var answers = {};
    function cross(a, b) { return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]; }
    function apply(m, v) { return [0, 1, 2].map(function(i) { return m[i][0] * v[0] + m[i][1] * v[1] + m[i][2] * v[2]; }); }
    function len(v) { return Math.sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
    // The direction the simulation flattens most (of the rows' cross products).
    function confusion(m) {
        var best = null, bestR = 1e9;
        [[0, 1], [0, 2], [1, 2]].forEach(function(p) {
            var v = cross(m[p[0]], m[p[1]]), l = len(v);
            if (l < 1e-6) return;
            var r = len(apply(m, v)) / l;
            if (r < bestR) { bestR = r; best = v; }
        });
        var mx = Math.max(Math.abs(best[0]), Math.abs(best[1]), Math.abs(best[2]));
        return best.map(function(c) { return c / mx; });
    }
    function drawTest() {
        var cols = AMOUNTS.length, cell = 52, gap = 12, w = cols * (cell + gap), h = AXES.length * (cell / 2 + gap + 6);
        testCanvas.width = w; testCanvas.height = h;
        testCanvas.style.setProperty('width', w + 'px');
        testCanvas.style.setProperty('height', h + 'px');
        var g = testCanvas.getContext('2d');
        g.fillStyle = '#181a1d'; g.fillRect(0, 0, w, h);
        AXES.forEach(function(ax, row) {
            var v = confusion(SIM[ax[0]]), base = 0.22, y = row * (cell / 2 + gap + 6) + 3;
            AMOUNTS.forEach(function(d, i) {
                var x = i * (cell + gap) + gap / 2;
                var a = v.map(function(c) { return srgb(base + d * c); });
                var b = v.map(function(c) { return srgb(base - d * c); });
                g.fillStyle = rgb(a[0], a[1], a[2]); g.fillRect(x, y, cell / 2, cell / 2);
                g.fillStyle = rgb(b[0], b[1], b[2]); g.fillRect(x + cell / 2, y, cell / 2, cell / 2);
                if (answers[ax[0]] === i) { g.strokeStyle = '#3d8bfd'; g.lineWidth = 2; g.strokeRect(x - 2, y - 2, cell + 4, cell / 2 + 4); }
            });
        });
        testCanvas._cell = cell; testCanvas._gap = gap;
    }
    function suggest() {
        var got = AXES.map(function(a) { return answers[a[0]]; });
        if (got.some(function(x) { return x === undefined; })) {
            testText.textContent = 'In each row, click the faintest pair you can still see as two colours.';
            useBtn.style.setProperty('display', 'none');
            return;
        }
        var best = Math.max.apply(null, got), worst = Math.min.apply(null, got), wi = got.indexOf(worst);
        if (best - worst < 2) {
            suggestion = null;
            testText.textContent = 'You told every kind of colour apart about as well: no filter needed.';
            useBtn.style.setProperty('display', 'none');
            endTest();
            return;
        }
        endTest();
        var strength = Math.min(1, Math.max(0.4, (best - worst) / 4));
        suggestion = { mode: AXES[wi][0], strength: strength };
        testText.textContent = AXES[wi][1] + ' differences were the hardest for you. A ' + AXES[wi][1].toLowerCase() +
            ' correction at ' + Math.round(strength * 100) + '% moves them where you can see them.';
        useBtn.style.setProperty('display', 'inline-block');
    }

    (function() {
        var pg = el('div', null, tab.page);
        pattern = el('canvas', null, pg);
        pattern.id = 'pattern';
        UI.css(el('div', 'group-hint', pg, 'Brightness: the darkest squares on the left should be just apart from black. Contrast: the lightest on the right just apart from white. The ramp should run smooth.'),
               { margin: '6px 0 10px 0' });

        var p = VP.group(tab.page, {
            title: 'Picture', part: 'picture',
            toggle: { label: 'On', get: function() { return UI.get(key('bypass')) !== true; },
                      set: function(v) { UI.set(key('bypass'), !v, true); } }
        });
        p.toggle.el.id = 'picture-on';
        function s(label, k, min, max, step, fmt, snap) {
            var c = UI.slider(p.body, { label: label, key: key(k), min: min, max: max, step: step, fmt: fmt,
                                        snap: snap, snapBy: snap !== undefined ? step * 1.5 : 0 });
            c.input.id = 'pic-' + k;
            sliders.push(c);
            return c;
        }
        function signed(v, scale, unit) { var n = Math.round(v * scale); return (n > 0 ? '+' : '') + n + (unit || ''); }
        s('Brightness', 'brightness', -0.5, 0.5, 0.01, function(v) { return signed(v, 100, '%'); }, 0);
        s('Contrast', 'contrast', 0.25, 3, 0.01, function(v) { return Math.round(v * 100) + '%'; }, 1);
        s('Gamma', 'gamma', 0.4, 2.5, 0.01, function(v) { return v.toFixed(2); }, 1);
        s('Saturation', 'saturation', 0, 3, 0.01, function(v) { return Math.round(v * 100) + '%'; }, 1);
        s('Temperature', 'temperature', -1, 1, 0.01, function(v) { return Math.abs(v) < 0.005 ? 'neutral' : (v > 0 ? 'warm ' : 'cool ') + Math.round(Math.abs(v) * 100); }, 0);
        s('Tint', 'tint', -1, 1, 0.01, function(v) { return Math.abs(v) < 0.005 ? 'neutral' : (v > 0 ? 'magenta ' : 'green ') + Math.round(Math.abs(v) * 100); }, 0);
        s('Sharpen', 'sharpen', 0, 1, 0.01, function(v) { return v <= 0 ? 'off' : Math.round(v * 100) + '%'; });
        var ir = VP.row(p.body, '');
        UI.toggle(ir, { label: 'Invert colours', key: key('invert') }).el.id = 'pic-invert';

        var cv = VP.group(tab.page, { title: 'Colour vision', part: 'colorVision',
            hint: 'Correction moves the differences a weak kind of cone misses into ones it sees. Simulation shows the window as that eye sees it, for checking your own app.' });
        var mr = VP.row(cv.body, 'Filter for');
        UI.seg(mr, { key: 'graphics.colorVision.mode', options: [
            ['none', 'None'], ['protan', 'Red-weak', 'Protanomaly / protanopia'], ['deutan', 'Green-weak', 'Deuteranomaly / deuteranopia (the most common)'],
            ['tritan', 'Blue-weak', 'Tritanomaly / tritanopia'], ['mono', 'Greyscale', 'No colour at all']] }).el.id = 'cv-mode';
        var fr = VP.row(cv.body, 'Way');
        UI.seg(fr, { key: 'graphics.colorVision.filter', options: [['correct', 'Correct'], ['simulate', 'Simulate']] }).el.id = 'cv-filter';
        var st = UI.slider(cv.body, { label: 'Strength', key: 'graphics.colorVision.strength', min: 0, max: 1, step: 0.01, fmt: UI.pctText });
        sliders.push(st);

        var t = UI.group(tab.page, { title: 'Colour test', hint: 'Takes a minute. Your filters are set aside while you take it.' });
        testCanvas = el('canvas', null, t.body);
        testCanvas.id = 'cv-test';
        testCanvas.addEventListener('click', function(e) {
            var r = testCanvas.getBoundingClientRect();
            var x = e.clientX - r.left, y = e.clientY - r.top;
            var cell = testCanvas._cell, gap = testCanvas._gap;
            var row = Math.floor(y / (cell / 2 + gap + 6)), col = Math.floor(x / (cell + gap));
            if (row < 0 || row >= AXES.length || col < 0 || col >= AMOUNTS.length) return;
            beginTest();
            answers[AXES[row][0]] = col;
            drawTest();
            suggest();
        });
        var tr = el('div', 'row', t.body);
        UI.css(tr, { height: 'auto', 'line-height': '20px', 'white-space': 'normal', 'margin-top': '8px' });
        testText = el('span', 'muted', tr, '');
        testText.id = 'cv-result';
        var br = el('div', 'row', t.body);
        useBtn = UI.button(br, 'Use it', function() {
            if (!suggestion) return;
            endTest();
            bro.settings.set('graphics.colorVision.mode', suggestion.mode);
            bro.settings.set('graphics.colorVision.filter', 'correct');
            bro.settings.set('graphics.colorVision.strength', suggestion.strength);
            UI.refreshAll();
        }, 'primary');
        useBtn.id = 'cv-use';
        UI.button(br, 'Start over', function() { answers = {}; drawTest(); suggest(); }, 'ghost');
        UI.button(br, 'Done', function() { endTest(); }, 'ghost').id = 'cv-done';
    })();

    // The test is taken with the picture and filters set aside (as an app
    // that turns them off would); they return when it ends or the tab is left.
    function beginTest() {
        if (!out || savedPolicy) return;
        savedPolicy = out.policy();
        out.allow({ picture: false, colorVision: false });
    }
    function endTest() {
        if (!out || !savedPolicy) return;
        out.allow(savedPolicy);
        savedPolicy = null;
    }
    tab.show = function() {
        drawPattern(Math.min(VP.width(), 900));
        drawTest();
        suggest();
    };
    tab.hide = endTest;

    tab.resize = function(w) {
        drawPattern(Math.min(w, 900));
        var sw = Math.max(160, Math.min(380, w - 30 - 120 - 120));
        sliders.forEach(function(s) { s.input.style.setProperty('width', sw + 'px'); s.value.style.setProperty('width', '100px'); });
    };
})();
