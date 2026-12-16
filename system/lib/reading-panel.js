// The Reading settings panel (system/settings/reading.html): what the viewer
// asks of every page (engine/viewer_style.h). Text: size, a minimum, a font,
// line, letter, word and paragraph spacing. Colours: contrast, forced colours
// (a palette that replaces every page's), less transparency. The panels
// themselves follow too, and a sample shows a page's look under them.
(function() {
    var UI = PanelUI, el = UI.el;
    var RP = PanelTabs.create({
        resetAll: { label: 'Reset all reading…', what: 'every reading setting',
                    prefixes: ['text', 'appearance.contrast', 'appearance.forcedColors', 'appearance.reduceTransparency'], id: 'reset-reading' }
    });
    window.ReadingPanel = RP;
    var sliders = [];

    function sample(parent) {
        var s = el('div', 'sample', parent);
        el('h3', null, s, 'A page as an app draws it');
        el('p', null, s, 'Reading is easier when the text is large enough, the lines have room, and the colours are ones you can tell apart.');
        var p = el('p', null, s, 'Small print sits here, ');
        var a = el('a', null, p, 'with a link');
        a.href = '#';
        p.appendChild(document.createTextNode(' inside it.'));
        el('button', null, s, 'A button');
        return s;
    }

    // ── Text ──────────────────────────────────────────────────────────────
    var tx = RP.addTab('text', 'Text', { what: 'text settings', resets: function() { return ['text']; } });
    (function() {
        var size = RP.group(tx.page, { title: 'Size', hint: 'Every page\'s text, without changing the rest of its layout.' });
        sliders.push(UI.slider(size.body, { label: 'Text size', key: 'text.scale', min: 0.5, max: 3, step: 0.05, snap: 1, snapBy: 0.04,
            fmt: function(v) { return Math.abs(v - 1) < 0.005 ? "the app's" : Math.round(v * 100) + '%'; } }));
        sliders.push(UI.slider(size.body, { label: 'Smallest', key: 'text.minSize', min: 0, max: 32, step: 1,
            fmt: function(v) { return v > 0 ? 'no text under ' + Math.round(v) + ' px' : 'no minimum'; } }));

        var font = RP.group(tx.page, { title: 'Font', hint: 'Put ahead of every page\'s own; code keeps its monospace.' });
        var fr = RP.row(font.body, 'Font');
        var FONTS = [['', "The app's"], ['Atkinson Hyperlegible', 'Atkinson Hyperlegible'], ['OpenDyslexic', 'OpenDyslexic'],
                     ['Lexend', 'Lexend'], ['Verdana', 'Verdana'], ['Arial', 'Arial'], ['Georgia', 'Georgia'], ['Segoe UI', 'Segoe UI']];
        var sel = UI.select(fr, { key: 'text.font', options: FONTS, width: 220 });
        sel.el.id = 'text-font';
        UI.spacer(fr, 10);
        var other = el('input', null, fr);
        other.type = 'text';
        other.id = 'text-font-other';
        other.placeholder = 'or any installed font';
        UI.css(other, { width: '180px' });
        other.addEventListener('change', function() { UI.write('text.font', other.value.trim()); UI.refreshAll(); });
        UI.onRefresh(function() {
            var f = String(bro.settings.get('text.font') || '');
            other.value = FONTS.some(function(o) { return o[0] === f; }) ? '' : f;
        });

        var sp = RP.group(tx.page, { title: 'Spacing', hint: 'At least this much, wherever a page sets less.' });
        var pr = RP.row(sp.body, '');
        UI.button(pr, 'Comfortable spacing', function() {
            // WCAG 2.2's text spacing: line 1.5, letters 0.12, words 0.16, paragraphs 2.
            UI.write('text.lineHeight', 1.5);
            UI.write('text.letterSpacing', 0.12);
            UI.write('text.wordSpacing', 0.16);
            UI.write('text.paragraphSpacing', 2);
            UI.refreshAll();
        }, 'small').id = 'text-spacing-preset';
        function times(off, unit) { return function(v) { return v > 0 ? v.toFixed(2) + unit : off; }; }
        sliders.push(UI.slider(sp.body, { label: 'Lines', key: 'text.lineHeight', min: 0, max: 3, step: 0.05, fmt: times("the app's", '× the text') }));
        sliders.push(UI.slider(sp.body, { label: 'Letters', key: 'text.letterSpacing', min: 0, max: 0.5, step: 0.01, fmt: times("the app's", ' em') }));
        sliders.push(UI.slider(sp.body, { label: 'Words', key: 'text.wordSpacing', min: 0, max: 1, step: 0.01, fmt: times("the app's", ' em') }));
        sliders.push(UI.slider(sp.body, { label: 'Paragraphs', key: 'text.paragraphSpacing', min: 0, max: 4, step: 0.1, fmt: times("the app's", ' em after') }));

        var sg = RP.group(tx.page, { title: 'Sample' });
        sample(sg.body);
    })();

    // ── Colours ───────────────────────────────────────────────────────────
    var co = RP.addTab('colours', 'Colours', {
        what: 'colour settings', resets: function() { return ['appearance.contrast', 'appearance.forcedColors', 'appearance.reduceTransparency']; }
    });
    (function() {
        var c = RP.group(co.page, { title: 'Contrast', hint: 'Pages that ask (@media (prefers-contrast)) draw with more or less contrast.' });
        var cr = RP.row(c.body, 'Contrast');
        UI.seg(cr, { key: 'appearance.contrast', options: [['no-preference', 'As the app draws'], ['more', 'More'], ['less', 'Less']] }).el.id = 'contrast';
        var tr = RP.row(c.body, 'Transparency');
        UI.toggle(tr, { key: 'appearance.reduceTransparency', label: 'Less (pages that ask drop see-through panels)' }).el.id = 'reduce-transparency';

        var f = RP.group(co.page, { title: 'Forced colours',
            hint: 'Your palette replaces every page\'s: text, backgrounds, links and buttons. Pictures, video and 3D keep theirs.' });
        var PALETTES = [
            ['off', "The app's", '#2b2d31', '#e4e7eb', '#7fb2ff'],
            ['dark', 'Dark', '#000000', '#ffffff', '#ffff00'],
            ['light', 'Light', '#ffffff', '#000000', '#00009f'],
            ['deep', 'Deep', '#202020', '#ffffff', '#75e9fc'],
            ['warm', 'Warm', '#fffaef', '#3d3d3d', '#1c5e75'],
            ['custom', 'Yours', null, null, null]
        ];
        var row = el('div', null, f.body);
        row.id = 'palettes';
        var swatches = [];
        PALETTES.forEach(function(p) {
            var s = el('span', 'swatch', row);
            s.setAttribute('data-palette', p[0]);
            var bg = p[2], fg = p[3], ln = p[4];
            function paint() {
                if (p[0] === 'custom') {
                    bg = String(bro.settings.get('appearance.forcedColors.background'));
                    fg = String(bro.settings.get('appearance.forcedColors.text'));
                    ln = String(bro.settings.get('appearance.forcedColors.link'));
                }
                s.style.setProperty('background-color', bg);
                s.style.setProperty('color', fg);
            }
            el('div', null, s, p[1]);
            var l = el('div', 'sw-link', s, 'a link');
            s.addEventListener('click', function() { UI.write('appearance.forcedColors', p[0]); UI.refreshAll(); });
            swatches.push(function() {
                paint();
                l.style.setProperty('color', ln);
                s.className = 'swatch' + (String(bro.settings.get('appearance.forcedColors')) === p[0] ? ' on' : '');
            });
        });
        UI.onRefresh(function() { swatches.forEach(function(f) { f(); }); });

        var mine = RP.group(co.page, { title: 'Your palette', hint: 'Colours as #rrggbb. Used when Yours is chosen.' });
        [['background', 'Background'], ['text', 'Text'], ['link', 'Links'], ['button', 'Buttons'], ['buttonText', 'Button text'], ['highlight', 'Highlight']]
            .forEach(function(k) {
                var r = RP.row(mine.body, k[1]);
                var key = 'appearance.forcedColors.' + k[0];
                var inp = el('input', null, r);
                inp.type = 'text';
                inp.id = 'fc-' + k[0];
                UI.css(inp, { width: '90px' });
                var chip = el('span', null, r, '');
                UI.css(chip, { display: 'inline-block', width: '22px', height: '22px', 'border-radius': '4px', 'margin-left': '8px',
                               'vertical-align': 'middle', border: '1px solid #3a4048', 'forced-color-adjust': 'none' });
                inp.addEventListener('change', function() {
                    var v = inp.value.trim();
                    if (/^#[0-9a-fA-F]{6}$/.test(v)) { UI.write(key, v.toLowerCase()); UI.refreshAll(); }
                });
                UI.onRefresh(function() {
                    inp.value = String(bro.settings.get(key));
                    chip.style.setProperty('background-color', inp.value);
                });
            });

        var sg = RP.group(co.page, { title: 'Sample' });
        sample(sg.body);
    })();

    RP.resize = function(w) {
        var sw = Math.max(160, Math.min(380, w - 30 - 120 - 170));
        sliders.forEach(function(s) { s.input.style.setProperty('width', sw + 'px'); s.value.style.setProperty('width', '150px'); });
    };
    tx.resize = co.resize = RP.resize;
})();
