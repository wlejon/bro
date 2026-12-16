// The Video panel's Comfort tab (system/settings/video.html): what makes a
// scene easier to watch for long (graphics.comfort.*): a wider or narrower
// view than the app's, its lens effects off, and reduced motion, which pages
// see as @media (prefers-reduced-motion: reduce).
(function() {
    var VP = VideoPanel, UI = VP.UI, el = VP.el;

    var tab = VP.addTab('comfort', 'Comfort', { what: 'comfort settings', resets: function() { return ['graphics.comfort']; } });
    var sliders = [];

    (function() {
        var v = VP.group(tab.page, { title: 'View', part: 'comfort',
            hint: 'A wider view than the app\'s eases motion sickness for many; a narrower one makes things larger.' });
        var fov = UI.slider(v.body, { label: 'Field of view', key: 'graphics.comfort.fov', min: 0.5, max: 2, step: 0.01, snap: 1, snapBy: 0.02,
            fmt: function(x) {
                if (Math.abs(x - 1) < 0.005) return "the app's";
                // What a 60 degree view becomes, as a sense of scale.
                var d = 2 * Math.atan(Math.tan(Math.PI / 6) * x) * 180 / Math.PI;
                return '60° → ' + Math.round(d) + '°';
            } });
        fov.input.id = 'comfort-fov';
        sliders.push(fov);

        var m = VP.group(tab.page, { title: 'Motion', part: 'comfort' });
        var lr = VP.row(m.body, 'Lens effects', 'Depth of field and tilt-shift blur');
        UI.toggle(lr, { key: 'graphics.comfort.lensEffects', label: 'Depth of field and tilt-shift' }).el.id = 'comfort-lens';
        var rr = VP.row(m.body, 'Reduce motion');
        UI.toggle(rr, { key: 'graphics.comfort.reduceMotion', label: 'Ask pages for less motion; lens effects off' }).el.id = 'comfort-motion';
        UI.css(el('div', 'group-hint', m.body, 'Pages that honour it (@media (prefers-reduced-motion)) drop their animations and parallax.'),
               { margin: '4px 0 0 0' });
    })();

    tab.resize = function(w) {
        var sw = Math.max(160, Math.min(380, w - 30 - 120 - 130));
        sliders.forEach(function(s) { s.input.style.setProperty('width', sw + 'px'); s.value.style.setProperty('width', '110px'); });
    };
})();
