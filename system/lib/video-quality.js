// The Video panel's Quality tab (system/settings/video.html): the viewer's
// choices over every scene's own render settings (graphics.quality.*,
// scene/quality_override.h). Each choice starts at "App": what the app set,
// unchanged. A preset sets them all at once; any other mix shows as Custom.
(function() {
    var VP = VideoPanel, UI = VP.UI, el = VP.el;

    var tab = VP.addTab('quality', 'Quality', { what: 'quality settings', resets: function() { return ['graphics.quality']; } });

    var NEUTRAL = {
        antialiasing: 'app', upscale: 0, sharpness: -1, resolution: 1, shadows: 'app', ambientOcclusion: 'app',
        reflections: 'app', bounce: 'app', rayTracing: true, bloom: 1, dither: 'app', frameBudget: 0
    };
    function preset(over) {
        var p = {};
        for (var k in NEUTRAL) p[k] = Object.prototype.hasOwnProperty.call(over, k) ? over[k] : NEUTRAL[k];
        return p;
    }
    var PRESETS = [
        ['app', 'App', 'Everything as the app set it', preset({})],
        ['low', 'Low', 'For a slow GPU or a long battery', preset({
            antialiasing: 'fxaa', resolution: 0.75, shadows: 'low', ambientOcclusion: 'off', reflections: 'off',
            bounce: 'off', rayTracing: false, bloom: 0.5 })],
        ['medium', 'Medium', 'Temporal antialiasing drawn at three quarters and filled in', preset({
            antialiasing: 'taa', upscale: 0.75, shadows: 'medium', ambientOcclusion: 'on', reflections: 'off',
            bounce: 'on', rayTracing: false })],
        ['high', 'High', 'Full resolution, every light', preset({
            antialiasing: 'taa', upscale: 1, shadows: 'high', ambientOcclusion: 'on', reflections: 'on', bounce: 'on' })],
        ['ultra', 'Ultra', 'Drawn at one and a half times the window and brought down, contact shadows long', preset({
            antialiasing: 'taa', upscale: 1, resolution: 1.5, shadows: 'ultra', ambientOcclusion: 'on', reflections: 'on',
            bounce: 'on' })]
    ];
    function key(k) { return 'graphics.quality.' + k; }
    function same(a, b) { return String(a) === String(b); }
    function currentPreset() {
        for (var i = 0; i < PRESETS.length; i++) {
            var p = PRESETS[i][3], all = true;
            for (var k in p) if (!same(UI.get(key(k)), p[k])) { all = false; break; }
            if (all) return PRESETS[i][0];
        }
        return 'custom';
    }
    function applyPreset(id) {
        var p = PRESETS.filter(function(x) { return x[0] === id; })[0];
        if (!p) return;
        for (var k in p[3]) UI.set(key(k), p[3][k]);
        UI.flush();
        UI.refreshAll();
    }

    var sliders = [], upscaleRow, sharpRow, rtNote, presetSeg;
    (function() {
        var pg = UI.group(tab.page, { title: 'Preset', hint: 'A starting point for every choice below; change any of them after.' });
        var pr = VP.row(pg.body, 'Quality');
        presetSeg = UI.seg(pr, { options: PRESETS.map(function(p) { return [p[0], p[1], p[2]]; }).concat([['custom', 'Custom', 'Your own mix']]),
                     get: currentPreset, set: applyPreset });
        presetSeg.el.id = 'preset';

        var aa = VP.group(tab.page, { title: 'Resolution and antialiasing', part: 'quality',
            hint: 'Temporal antialiasing gathers several frames into each one: the smoothest edges and leaves, and with upscaling it can draw fewer pixels and fill the rest in.' });
        var ar = VP.row(aa.body, 'Antialiasing');
        UI.seg(ar, { key: key('antialiasing'), onChange: function() { UI.refreshAll(); }, options: [
            ['app', 'App'], ['off', 'Off'], ['fxaa', 'FXAA', 'Fast: smooths edges in the finished picture'],
            ['taa', 'Temporal', 'Gathers frames: smoothest, can upscale'],
            ['msaa2', 'MSAA 2×'], ['msaa4', 'MSAA 4×'], ['msaa8', 'MSAA 8×', 'Multisampled geometry edges; costly at high resolution']] }).el.id = 'aa';
        var up = UI.slider(aa.body, { label: 'Upscaling', key: key('upscale'), min: 0.45, max: 1, step: 0.05,
            fmt: function(v) { return v < 0.5 ? 'app' : Math.round(v * 100) + '% drawn'; },
            fromUi: function(v) { return v < 0.5 ? 0 : v; }, toUi: function(v) { return v < 0.5 ? 0.45 : v; } });
        upscaleRow = up.row;
        var sh = UI.slider(aa.body, { label: 'Sharpening', key: key('sharpness'), min: -0.05, max: 1, step: 0.05,
            fmt: function(v) { return v < 0 ? 'app' : Math.round(v * 100) + '%'; },
            fromUi: function(v) { return v < 0 ? -1 : v; }, toUi: function(v) { return v < 0 ? -0.05 : v; } });
        sharpRow = sh.row;
        var res = UI.slider(aa.body, { label: 'Render resolution', key: key('resolution'), min: 0.25, max: 2, step: 0.05,
            snap: 1, snapBy: 0.04, fmt: function(v) { return Math.round(v * 100) + '%'; } });
        sliders.push(up, sh, res);

        var li = VP.group(tab.page, { title: 'Lighting', part: 'quality' });
        function choice(label, k, opts, hint) {
            var r = VP.row(li.body, label, hint);
            var s = UI.seg(r, { key: key(k), options: opts });
            s.el.id = 'q-' + k;
            return s;
        }
        var APP_OFF_ON = [['app', 'App'], ['off', 'Off'], ['on', 'On']];
        choice('Shadows', 'shadows', [['app', 'App'], ['low', 'Low', 'Hard edges, no contact shadows'], ['medium', 'Medium'],
                                      ['high', 'High', 'Softest filter'], ['ultra', 'Ultra', 'Softest filter, long contact shadows']]);
        choice('Ambient occlusion', 'ambientOcclusion', APP_OFF_ON, 'Darkening in creases and corners');
        choice('Reflections', 'reflections', APP_OFF_ON, 'Surfaces reflecting the scene');
        choice('Bounce light', 'bounce', APP_OFF_ON, 'Light passed on from one surface to the next');
        var rr = VP.row(li.body, 'Ray tracing');
        UI.toggle(rr, { key: key('rayTracing'), label: 'Where the GPU has it' }).el.id = 'q-rayTracing';
        rtNote = el('span', 'faint', rr, '');

        var fx = VP.group(tab.page, { title: 'Effects', part: 'quality' });
        var bl = UI.slider(fx.body, { label: 'Bloom', key: key('bloom'), min: 0, max: 2, step: 0.05, snap: 1, snapBy: 0.04,
            fmt: function(v) { return v <= 0 ? 'off' : Math.round(v * 100) + '%'; } });
        sliders.push(bl);
        var dr = VP.row(fx.body, 'Dither', 'A faint fixed noise that keeps smooth gradients like a sky from banding');
        UI.seg(dr, { key: key('dither'), options: APP_OFF_ON }).el.id = 'q-dither';

        var bu = VP.group(tab.page, { title: 'Frame budget', part: 'quality',
            hint: 'Scenes spend what a frame leaves under this on world work (shadow pages, the sky), and less while frames run over it.' });
        var bs = UI.slider(bu.body, { label: 'GPU time', key: key('frameBudget'), min: 0, max: 33.4, step: 0.1,
            fmt: function(v) { return v <= 0 ? 'app' : v.toFixed(1) + ' ms (' + Math.round(1000 / v) + ' fps)'; } });
        sliders.push(bs);
    })();

    function showTemporal() {
        var t = UI.get(key('antialiasing')) === 'taa';
        upscaleRow.style.setProperty('opacity', t || UI.get(key('antialiasing')) === 'app' ? '1' : '0.4');
        sharpRow.style.setProperty('opacity', t || UI.get(key('antialiasing')) === 'app' ? '1' : '0.4');
    }
    UI.onRefresh(showTemporal);
    tab.show = function() {
        var inf = VP.info();
        rtNote.textContent = inf.rayTracing === false ? '  this GPU has none' : '';
        showTemporal();
    };
    // (Any choice changed shows in the preset: one of them, or Custom.)
    tab.tick = function() { presetSeg.refresh(); showTemporal(); };
    tab.resize = function(w) {
        var sw = Math.max(160, Math.min(380, w - 30 - 120 - 150));
        sliders.forEach(function(s) { s.input.style.setProperty('width', sw + 'px'); s.value.style.setProperty('width', '140px'); });
    };
})();
