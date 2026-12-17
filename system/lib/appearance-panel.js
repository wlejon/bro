// The Appearance settings panel (system/settings/appearance.html): the
// viewer's accent colour, focus rings a page cannot hide, and how fast pages'
// CSS animations run (engine/viewer_style.h). The panels follow too.
(function() {
    var UI = PanelUI, el = UI.el;
    var AP = PanelTabs.create({
        resetAll: { label: 'Reset all appearance…', what: 'every appearance setting',
                    prefixes: ['appearance.accent', 'appearance.focusRing', 'appearance.animationSpeed'], id: 'reset-appearance' }
    });
    window.AppearancePanel = AP;
    var sliders = [];

    // A row of colour swatches over one key ('' first: the app's own), and a
    // text field for any #rrggbb.
    function swatches(parent, key, colours, id) {
        var row = el('span', null, parent);
        row.id = id;
        var paints = [];
        colours.forEach(function(c) {
            var s = el('span', 'swatch', row);
            s.setAttribute('data-colour', c[0]);
            s.title = c[1];
            if (c[0]) s.style.setProperty('background-color', c[0]);
            s.addEventListener('click', function() { UI.write(key, c[0]); UI.refreshAll(); });
            paints.push(function(v) { s.className = 'swatch' + (c[0] ? '' : ' app') + (v === c[0] ? ' on' : ''); });
        });
        var inp = el('input', null, row);
        inp.type = 'text';
        inp.id = id + '-hex';
        inp.placeholder = '#rrggbb';
        UI.css(inp, { width: '80px' });
        inp.addEventListener('change', function() {
            var v = inp.value.trim();
            if (v === '' || /^#[0-9a-fA-F]{6}$/.test(v)) { UI.write(key, v.toLowerCase()); UI.refreshAll(); }
        });
        UI.onRefresh(function() {
            var v = String(bro.settings.get(key) || '');
            paints.forEach(function(p) { p(v); });
            inp.value = colours.some(function(c) { return c[0] === v; }) ? '' : v;
        });
    }

    // ── Accent and focus ──────────────────────────────────────────────────
    var af = AP.addTab('accent', 'Accent and focus', {
        what: 'accent and focus settings', resets: function() { return ['appearance.accent', 'appearance.focusRing']; }
    });
    (function() {
        var a = AP.group(af.page, { title: 'Accent colour',
            hint: 'Checkboxes, sliders and anything a page draws in the system accent, wherever the page leaves it to you.' });
        swatches(RP(a.body, 'Accent'), 'appearance.accent', [
            ['', "The app's"], ['#3d8bfd', 'Blue'], ['#8e5cf7', 'Purple'], ['#e0569b', 'Pink'], ['#e5484d', 'Red'],
            ['#f2872f', 'Orange'], ['#f5c400', 'Yellow'], ['#3fb950', 'Green'], ['#12a5a5', 'Teal'], ['#8b949e', 'Graphite']
        ], 'accent');

        var f = AP.group(af.page, { title: 'Focus ring',
            hint: 'What has the keyboard\'s focus, outlined in every page, even one that hides its own. Press Tab to see it here.' });
        var fr = RP(f.body, 'Ring');
        UI.seg(fr, { key: 'appearance.focusRing',
                     options: [['app', "The app's"], ['visible', 'Always shown'], ['strong', 'Thick']] }).el.id = 'focus-ring';
        swatches(RP(f.body, 'Colour'), 'appearance.focusRing.color', [
            ['', 'The accent'], ['#ffd400', 'Yellow'], ['#ffffff', 'White'], ['#000000', 'Black'], ['#ff2bd6', 'Magenta'], ['#00e5ff', 'Cyan']
        ], 'ring-colour');

        var sg = AP.group(af.page, { title: 'Sample' });
        var s = el('div', 'sample', sg.body);
        el('p', null, s, 'A page\'s accent controls and buttons, one of them hiding its focus outline:');
        var c = el('input', null, s);
        c.type = 'checkbox';
        c.checked = true;
        var r = el('input', null, s);
        r.type = 'range';
        UI.css(r, { width: '140px', 'margin-left': '8px', 'vertical-align': 'middle' });
        el('button', 'sys', s, 'Accent button').style.setProperty('margin-left', '8px');
        el('button', 'own', s, 'No outline');
    })();

    // ── Animation ─────────────────────────────────────────────────────────
    var an = AP.addTab('animation', 'Animation', { what: 'animation settings', resets: function() { return ['appearance.animationSpeed']; } });
    (function() {
        var g = AP.group(an.page, { title: 'Speed',
            hint: 'How fast pages\' transitions and animations run: menus opening, fades, slides. Off finishes them at once. ' +
                  'A game\'s own motion follows the Speed in Video, Comfort.' });
        var pr = RP(g.body, '');
        [[0, 'Off'], [0.5, 'Slower'], [1, 'Normal'], [2, 'Faster']].forEach(function(p) {
            var b = UI.button(pr, p[1], function() { UI.write('appearance.animationSpeed', p[0]); UI.refreshAll(); }, 'small');
            b.setAttribute('data-speed', String(p[0]));
            UI.spacer(pr, 6);
        });
        sliders.push(UI.slider(g.body, { label: 'Speed', key: 'appearance.animationSpeed', min: 0, max: 3, step: 0.05, snap: 1, snapBy: 0.04,
            fmt: function(v) { return v < 0.01 ? 'off: at once' : Math.abs(v - 1) < 0.005 ? 'as the app' : v.toFixed(2) + '×'; } }));
        var sg = AP.group(an.page, { title: 'Sample' });
        var t = el('div', 'track', sg.body);
        el('div', 'mover', t);
    })();

    function RP(parent, label) { return AP.row(parent, label); }

    AP.resize = function(w) {
        var sw = Math.max(160, Math.min(380, w - 30 - 120 - 170));
        sliders.forEach(function(s) { s.input.style.setProperty('width', sw + 'px'); s.value.style.setProperty('width', '150px'); });
    };
    af.resize = an.resize = AP.resize;
})();
