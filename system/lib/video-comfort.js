// The Video panel's Comfort tab (system/settings/video.html): what makes a
// scene easier to watch for long (graphics.comfort.*): a wider or narrower
// view than the app's, its lens effects off, and reduced motion, which pages
// see as @media (prefers-reduced-motion: reduce). Flash reduction and the
// game speed sit outside the app's comfort policy: flash reduction applies
// in every app, and the speed in every app that follows it.
(function() {
    var VP = VideoPanel, UI = VP.UI, el = VP.el;

    var tab = VP.addTab('comfort', 'Comfort', { what: 'comfort settings', resets: function() { return ['graphics.comfort', 'time.speed']; } });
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

        // Every app, whatever it allows.
        var f = VP.group(tab.page, { title: 'Flashes',
            hint: 'The screen may brighten only so fast: a flash, a strobe or lightning across it comes out dim. Applies in every app.' });
        var fr = VP.row(f.body, 'Flash reduction');
        UI.seg(fr, { key: 'graphics.comfort.flashes', options: [['off', 'Off'], ['mild', 'Mild'], ['strong', 'Strong']] }).el.id = 'comfort-flashes';

        var s = VP.group(tab.page, { title: 'Speed', hint: 'The app\'s clock slower or faster: its animations, timers and game time. Sound keeps its pitch.' });
        var speed = UI.slider(s.body, { label: 'Game speed', key: 'time.speed', min: 0.25, max: 2, step: 0.05, snap: 1, snapBy: 0.03,
            fmt: function(x) { return Math.abs(x - 1) < 0.005 ? "the app's" : Math.round(x * 100) + '%'; } });
        speed.input.id = 'comfort-speed';
        sliders.push(speed);
        var refused = el('div', 'note', s.body, 'This app keeps its own pace: the speed applies in apps that follow it.');
        refused.id = 'speed-refused';
        UI.onRefresh(function() {
            refused.style.setProperty('display', __bro.settingsUI.followsViewerSpeed() ? 'none' : 'block');
        });
    })();

    tab.resize = function(w) {
        var sw = Math.max(160, Math.min(380, w - 30 - 120 - 130));
        sliders.forEach(function(s) { s.input.style.setProperty('width', sw + 'px'); s.value.style.setProperty('width', '110px'); });
    };
})();
